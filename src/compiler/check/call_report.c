/* compiler/check/call_report.c: diagnostics for call argument matching, inference failures, and nullable flow fixes. */
#include "base/chars.h"
#include "compiler/check/check_internal.h"
#include "compiler/syntax/walk.h"

#include <string.h>

static MsPos advance(MsPos pos, size_t bytes) {
  return (MsPos){pos.offset + (uint32_t)bytes, pos.line, pos.column + (uint32_t)bytes};
}

static void report_text(Body *body, MsPos pos, MsCode code, size_t length, MsStrBuild *text) {
  ms_check_report(body->program, body->module, pos, code, ms_strbuild_finish(text));
  if (length != 0) ms_check_attach_end(body->program, advance(pos, length));
}

MsName target_param_name(const Body *body, const Target *target, size_t index) {
  const MsParams *declared = target->ast != NULL ? target->ast : target->names;
  return declared != NULL && index < declared->len ? declared->ptr[index]->name
                                                   : ms_ty_params(&body->program->types, target->sig)[index].name;
}

bool target_positional(const Body *body, const Target *target, size_t index) {
  const bool value = target->ast == NULL && target->names == NULL &&
                     (target->ref.kind == MS_REF_LOCAL || target->ref.kind == MS_REF_PARAM || target->ref.kind == MS_REF_NONE);
  return value || (ms_ty_params(&body->program->types, target->sig)[index].flags & MS_PARAM_POSITIONAL) != 0;
}

static MsSpan param_name(const Body *body, const Target *target, size_t index) {
  return ms_names_span(body->program->names, target_param_name(body, target, index));
}

static void append_param_type(Body *body, MsStrBuild *out, MsTy ty) {
  MsStrBuild shown = ms_strbuild_new();
  ms_ty_show(&shown, body->program->names, &body->program->types, ty);
  MsSpan rest = ms_strbuild_span(&shown);
  size_t at = 0;
  while (ms_span_find(rest, ms_span_of_text("<invalid>"), &at) || ms_span_find(rest, ms_span_of_text("<unknown>"), &at)) {
    ms_strbuild_append(out, (MsSpan){rest.ptr, at});
    ms_strbuild_append_text(out, "_");
    rest = (MsSpan){rest.ptr + at + 9, rest.len - at - 9};
  }
  ms_strbuild_append(out, rest);
  ms_strbuild_free(&shown);
}

static void unknown_hint(Body *body, const Target *target, MsSpan name, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const size_t count = ms_ty_param_count(types, target->sig);
  MsSpanList names = {0};
  bool all_pos = count != 0;
  for (size_t i = 0; i < count; i++) {
    ms_span_list_push(&names, param_name(body, target, i));
    all_pos = all_pos && target_positional(body, target, i);
  }
  if (all_pos) {
    ms_strbuild_append_text(out, "; function values take positional arguments (");
    for (size_t i = 0; i < count; i++) {
      if (i != 0) ms_strbuild_append_text(out, ", ");
      append_param_type(body, out, ms_ty_params(types, target->sig)[i].ty);
    }
    ms_strbuild_append_text(out, "), so pass them without labels");
  } else if (!ms_suggest_did_you_mean(out, name, &names)) {
    if (count == 0) ms_strbuild_append_text(out, "; this call takes no arguments");
    else {
      ms_strbuild_append_text(out, "; parameters");
      if (target->name.len != 0) ms_strbuild_append_text(out, " of ");
      ms_strbuild_append(out, target->name);
      ms_strbuild_append_text(out, ": ");
      ms_suggest_list(out, &names, 12);
    }
  }
  ms_span_list_free(&names);
}

static void report_labelled(Body *body, const Target *target, const MsArg *arg, ArgState state) {
  const MsSpan name = ms_names_span(body->program->names, arg->name);
  if (state == ARG_DUPLICATE) {
    ms_check_reportf(body->program, body->module, arg->pos, MS_CODE(3002, 0), "duplicate argument %S; pass each argument once", name);
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "unknown argument %S", name);
  unknown_hint(body, target, name, &text);
  report_text(body, arg->pos, MS_CODE(3004, 0), 0, &text);
  ms_strbuild_free(&text);
}

bool body_param_omittable(const Body *body, const MsParam *param) {
  const MsTypeRef *ty = param->ty;
  return param->def != NULL || (ty != NULL && ty->kind == MS_TYPE_ARRAY) ||
         (ty != NULL && ty->kind == MS_TYPE_NAMED && ty->args.len == 1 &&
          ms_span_is_text(ms_names_span(body->program->names, ty->name), "Nullable"));
}

static bool omittable(const Body *body, const Target *target, const MsTyParam *param, size_t index) {
  const MsTyTable *types = &body->program->types;
  const MsParams *decl = target->ast != NULL ? target->ast : target->names;
  const bool void_payload = target->ref.kind == MS_REF_CASE && ms_ty_param_count(types, target->sig) == 1 &&
                            (ms_ty_is(types, param->ty, MS_BUILTIN_Void) || ms_ty_kind(types, param->ty) == MS_TY_VARIABLE);
  const bool c_field = target->ref.kind == MS_REF_TYPE && body_is_c_struct(body, ms_ty_result(types, target->sig));
  return void_payload || c_field || (param->flags & MS_PARAM_LIFTED) != 0 ||
         (decl != NULL ? index < decl->len && body_param_omittable(body, decl->ptr[index])
                       : ms_ty_is(types, param->ty, MS_BUILTIN_Nullable));
}

static void report_missing(Body *body, const Target *target, const MsExpr *call, const Matched *matched, size_t index) {
  const MsTyParam *param = &ms_ty_params(&body->program->types, target->sig)[index];
  const MsTy shown = matched->bound != NULL && target->vars.len != 0
                         ? ms_ty_subst(&body->program->types, param->ty, target->vars.ptr, matched->bound, target->vars.len)
                         : param->ty;
  if ((shown == MS_TY_NONE || ms_ty_has_variable(&body->program->types, shown)) && target->vars.len != 0) return;
  MsStrBuild text = ms_strbuild_new();
  const bool positional = target_positional(body, target, index);
  if (positional) ms_check_appendf(body->program, &text, "missing argument %zu: ", index + 1);
  else ms_check_appendf(body->program, &text, "missing argument %S: ", param_name(body, target, index));
  append_param_type(body, &text, shown);
  if (target->name.len != 0) ms_check_appendf(body->program, &text, " in call to %S", target->name);
  if (positional) ms_strbuild_append_text(&text, "; pass it positionally, without a label");
  else {
    ms_check_appendf(body->program, &text, "; add '%S: <", param_name(body, target, index));
    append_param_type(body, &text, shown);
    ms_strbuild_append_text(&text, ">'");
  }
  report_text(body, call->pos, MS_CODE(3003, 0), 0, &text);
  ms_strbuild_free(&text);
}

static bool is_bytes_list(Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) == MS_TY_INVALID || !ms_ty_is(types, ty, MS_BUILTIN_List) ||
      ms_ty_arg_count(types, ty) != 1) return false;
  const MsTy elem = ms_ty_args(types, ty)[0];
  return ms_ty_kind(types, elem) == MS_TY_INVALID || ms_ty_is(types, elem, MS_BUILTIN_UInt8) || ms_ty_is(types, elem, MS_BUILTIN_Int);
}

void body_report_arguments(Body *body, const Target *target, const MsExpr *call, const Matched *matched) {
  const bool report = !body->quiet;
  const MsTyTable *types = &body->program->types;
  MsTy bytes_list = MS_TY_NONE;
  if (ms_ty_is(types, target->nominal, MS_BUILTIN_Bytes)) {
    const MsTy octet = body_primitive(body, MS_BUILTIN_UInt8);
    bytes_list = body_std_type(body, "List", &octet, 1);
  }
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at];
    const ArgState state = (ArgState)matched->state[at];
    if (state == ARG_MATCHED) continue;
    const bool bytes_arg = bytes_list != MS_TY_NONE && at == 0 &&
                           (!arg->has_name || ms_span_is_text(ms_names_span(body->program->names, arg->name), "values"));
    if (report && !bytes_arg) {
      if (state == ARG_EXTRA)
        ms_check_reportf(body->program, body->module, arg->pos, MS_CHECK_TYPE,
                         "too many positional arguments; every parameter is already supplied, so remove this argument");
      else report_labelled(body, target, arg, state);
    }
    const bool empty = (arg->value->kind == MS_E_LIST && arg->value->u.list.len == 0) ||
                       (arg->value->kind == MS_E_MAP && arg->value->u.map.len == 0);
    const bool quiet = body->quiet;
    body->quiet = quiet || empty;
    const MsTy got = body_expr(body, arg->value, bytes_arg ? bytes_list : MS_TY_NONE);
    body->quiet = quiet;
    if (report && bytes_arg && !empty && got != MS_TY_NONE && ms_ty_kind(types, got) != MS_TY_INVALID && !is_bytes_list(body, got)) {
      ms_check_reportf(body->program, body->module, arg->value->pos, MS_CODE(3001, 1),
                       "expected List[UInt8] or List[Int], found %T (in argument of Bytes)%s", got,
                       ms_ty_is(types, got, MS_BUILTIN_String) ? "; to encode a String as UTF-8 bytes, call `.to_bytes()`" : "");
    }
  }
  for (size_t i = 0; i < matched->count; i++) {
    const MsTyParam *p = &ms_ty_params(types, target->sig)[i];
    bool named = false;
    const bool pos = target_positional(body, target, i);
    for (uint32_t at = 0; !pos && at < call->u.call.args.len && !named; at++) {
      named = call->u.call.args.ptr[at].has_name && call->u.call.args.ptr[at].name == target_param_name(body, target, i);
    }
    if (report && !named && matched->slot[i] < 0 && p->ty != MS_TY_NONE &&
        ms_ty_kind(types, p->ty) != MS_TY_INVALID && !omittable(body, target, p, i)) {
      report_missing(body, target, call, matched, i);
    }
  }
}

void body_context_append(Body *body, Context context, MsStrBuild *out) {
  if (context.text != NULL) {
    ms_check_appendf(body->program, out, " (in %s)", context.text);
  } else if (context.target != NULL && context.target->name.len != 0) {
    ms_check_appendf(body->program, out, " (in argument '%N' of %S)",
                     target_param_name(body, context.target, context.index), context.target->name);
  } else if (context.name != MS_NAME_EMPTY) {
    ms_check_appendf(body->program, out, " (in the initializer of '%N')", context.name);
  } else if (context.entry) {
    ms_strbuild_printf(out, " (in entry %zu of the literal, whose entries share one type)", context.index);
  }
}

bool body_only_callback_diagnostics(const MsCheckProgram *program, size_t before) {
  for (size_t i = before; i < program->diagnostics.len; i++) {
    const MsSpan msg = ms_string_span(&program->diagnostics.ptr[i].message);
    if (!ms_span_starts_with_text(msg, "cannot infer callback parameter") &&
        !ms_span_starts_with_text(msg, "unknown argument ") && !ms_span_starts_with_text(msg, "unknown type ")) return false;
  }
  return true;
}

/* An uninferred call stays quiet when the result it leans on is unknown: a written result naming an unknown type
 * is already reported, and a closure whose result no return has settled yet is checked again once one does, or
 * at the closure's end when none did. */
static bool result_pending(const Body *body) {
  return body->settling || (body->result != MS_TY_NONE && ms_ty_has_invalid(&body->program->types, body->result));
}

static bool uninferable(const Body *body, const MsInstance *instance, const MsTy *arg_tys, const Matched *matched,
                        size_t before, MsTy callee) {
  const MsSpan message = ms_string_span(&instance->message);
  const MsTyTable *types = &body->program->types;
  size_t found = 0;
  const bool unmet_bound = ms_span_find(message, ms_span_of_text(" does not satisfy "), &found) ||
                           ms_span_find(message, ms_span_of_text(" is not a member of the type set "), &found);
  if (body->quiet || !(unmet_bound || ms_span_starts_with_text(message, "cannot infer type argument")) ||
      !body_only_callback_diagnostics(body->program, before) || result_pending(body) ||
      ms_ty_has_invalid(types, callee)) return false;
  if (body->program->diagnostics.len > before) return true;
  for (size_t i = 0; i < matched->count; i++) {
    if (matched->slot[i] >= 0 && ms_ty_has_invalid(types, arg_tys[i])) return false;
  }
  return true;
}

static void report_uninferred(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance) {
  if (!target->constructor || instance->unbound.len == 0) {
    ms_check_report(body->program, body->module, call->pos, instance->code, ms_string_from_span(ms_string_span(&instance->message)));
    return;
  }
  if (target->ref.kind == MS_REF_CASE && ms_ty_is(&body->program->types, target->ref.owner, MS_BUILTIN_Result)) {
    /* A result is never written with type arguments, so the type comes from where the value goes. */
    ms_check_reportf(body->program, body->module, call->pos, MS_CODE(3080, 1),
                     "cannot infer the success type of this result; annotate the binding, e.g. r Int! := error(cause), or pass it where a T! is expected");
    return;
  }
  for (size_t i = 0; i < instance->unbound.len; i++) {
    ms_check_reportf(body->program, body->module, call->pos, MS_CODE(3080, 1),
                     "cannot infer constructor type argument %N; write the type arguments, e.g. Box[Int](...), or annotate the binding",
                     ms_ty_row(&body->program->types, instance->unbound.ptr[i])->name);
  }
}

void body_report_own_variables(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance, size_t before) {
  MsTyList bound = {0};
  bool missing = false;
  for (size_t at = 0; at < target->vars.len && at < instance->args.len; at++) {
    const MsTy arg = instance->args.ptr[at];
    const bool own = arg == target->vars.ptr[at] && body_has_foreign_variable(body, arg);
    ms_ty_list_push(&bound, own ? MS_TY_NONE : arg);
    missing = missing || own;
  }
  if (missing && !body->quiet && body->program->diagnostics.len == before) {
    MsInstance failed = {0};
    ms_check_missing_message(body->program, target->name, target->vars.ptr, bound.len, bound.ptr, &failed);
    report_uninferred(body, call, target, &failed);
    ms_instance_free(&failed);
  }
  ms_ty_list_free(&bound);
}

void body_report_conflict(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance,
                          const MsTy *arg_tys, const Matched *matched, size_t before) {
  const int32_t slot = matched->slot[instance->conflict];
  if (body->quiet || slot < 0) return;
  const MsArg *arg = &call->u.call.args.ptr[slot];
  const MsTy param = ms_ty_params(&body->program->types, target->sig)[instance->conflict].ty;
  bool bare = false, beside_literal = false;
  for (size_t at = 0; at < target->vars.len; at++) bare = bare || target->vars.ptr[at] == param;
  for (size_t at = 0; bare && at < matched->count; at++) {
    const bool other = at != instance->conflict && matched->slot[at] >= 0 &&
                       ms_ty_params(&body->program->types, target->sig)[at].ty == param;
    beside_literal = beside_literal || (other && call->u.call.args.ptr[matched->slot[at]].value->kind == MS_E_NUMBER);
  }
  const MsBuiltin shown = ms_ty_builtin(&body->program->types, arg_tys[instance->conflict]);
  const bool number = ms_builtin_is_int(shown) || ms_builtin_is_float(shown);
  if (!(bare && (arg->value->kind == MS_E_NUMBER || (beside_literal && !number)))) {
    ms_check_report(body->program, body->module, arg->pos, instance->code, ms_string_from_span(ms_string_span(&instance->message)));
  }
  for (size_t i = before; i < body->program->diagnostics.len; i++) {
    if (body->program->diagnostics.ptr[i].pos.offset == arg->value->pos.offset) return;
  }
  const MsTy wanted = ms_ty_subst(&body->program->types, param, target->vars.ptr, instance->args.ptr, target->vars.len);
  body_check_assignable(body, arg->value, arg_tys[instance->conflict], wanted,
                        (Context){.target = target, .index = instance->conflict});
}

bool body_report_inference_failure(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance,
                                   const MsTy *written, const Matched *matched, MsTy expected,
                                   size_t diagnostics_before, MsTy *partial) {
  if ((expected != MS_TY_NONE && ms_ty_has_invalid(&body->program->types, expected)) ||
      !uninferable(body, instance, written, matched, diagnostics_before, target->sig)) return false;
  report_uninferred(body, call, target, instance);
  if (target->constructor && instance->unbound.len != 0 && instance->args.len == target->vars.len) {
    *partial = ms_ty_result(&body->program->types, ms_ty_subst(&body->program->types, target->sig, target->vars.ptr,
                                                               instance->args.ptr, instance->args.len));
  }
  MsCheckDiagList *list = &body->program->diagnostics;
  if (list->len > diagnostics_before + 1) {
    const MsCheckDiag last = list->ptr[list->len - 1];
    memmove(list->ptr + diagnostics_before + 1, list->ptr + diagnostics_before,
            (list->len - 1 - diagnostics_before) * sizeof last);
    list->ptr[diagnostics_before] = last;
  }
  return true;
}

static void check_ignored_args(Body *body, const MsExpr *call) {
  for (uint32_t i = 0; i < call->u.call.args.len; i++) (void)body_expr(body, call->u.call.args.ptr[i].value, MS_TY_NONE);
}

bool body_report_optional_some(Body *body, const MsExpr *call, const Target *target) {
  const MsExpr *callee = call->u.call.callee;
  if (target->ref.kind != MS_REF_CASE || callee->kind != MS_E_NAME ||
      !ms_span_is_text(ms_names_span(body->program->names, callee->u.sym), "some") ||
      !ms_ty_is(&body->program->types, target->ref.owner, MS_BUILTIN_Nullable)) return false;
  check_ignored_args(body, call);
  if (!body->quiet) {
    ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                     "there is no some(...); a plain value converts where a T? is "
                     "expected, so pass it directly, or annotate the binding, e.g. x Int? := 5");
  }
  return true;
}

bool body_report_call_fallback(Body *body, const MsExpr *call, const Target *target) {
  MsTyTable *types = &body->program->types;
  if (target->sig != MS_TY_NONE && !ms_ty_is_invalid(types, target->sig) && ms_ty_kind(types, target->sig) != MS_TY_FUNCTION) {
    check_ignored_args(body, call);
    if (!body->quiet) {
      const MsExpr *callee = call->u.call.callee;
      MsTy owner = MS_TY_NONE;
      uint32_t index = 0;
      /* A local that hides a case of the same name (`error` hiding `error(cause)`) is the likely mistake. */
      if (callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) != NULL &&
          body_find_case(body, callee->u.sym, MS_TY_NONE, NULL, &owner, &index)) {
        ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                         "%N is not a function (it has type %T); the local `%N` hides the case %N(...), so rename the local",
                         callee->u.sym, target->sig, callee->u.sym, callee->u.sym);
        return true;
      }
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                       "%S is not a function (it has type %T); only functions and methods can be called, so remove the (...) or call a function instead",
                       target->name.len != 0 ? target->name : ms_span_of_text("callee"), target->sig);
    }
    return true;
  }
  if (target->nominal != MS_TY_NONE && ms_ty_kind(types, target->nominal) == MS_TY_CONTRACT) {
    check_ignored_args(body, call);
    if (!body->quiet) {
      const MsDef *def = body_def(body, target->nominal);
      MsTy shown = target->nominal;
      if (def != NULL && target->explicit_args.len == def->variables.len && def->variables.len != 0) {
        shown = ms_ty_subst(types, target->nominal, def->variables.ptr, target->explicit_args.ptr, def->variables.len);
      }
      ms_check_reportf(body->program, body->module, call->pos, MS_CODE(3000, 9),
                       "%T is an interface and cannot be constructed; a type whose methods match %T passes wherever %T is expected, so pass the value directly",
                       shown, shown, shown);
    }
    return true;
  }
  const MsExpr *callee = call->u.call.callee;
  const MsSymbol *sym = callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) == NULL
                            ? body_find_symbol(body, callee->u.sym) : NULL;
  if (sym != NULL && sym->decl != NULL && sym->decl->kind == MS_D_CONST) {
    check_ignored_args(body, call);
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                       "%N is a constant, not a function; remove the parentheses and write %N", callee->u.sym, callee->u.sym);
    }
    return true;
  }
  if (callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) == NULL && sym == NULL &&
      ms_builtin_primitive(ms_names_span(body->program->names, callee->u.sym)) != MS_BUILTIN_NONE) {
    const MsSpan name = ms_names_span(body->program->names, callee->u.sym);
    for (size_t i = 0; i < body->program->diagnostics.len; i++) {
      const MsCheckDiag *d = &body->program->diagnostics.ptr[i];
      MsStrBuild reused = ms_strbuild_new();
      ms_check_appendf(body->program, &reused, "duplicate or intrinsic name %S;", name);
      const bool match = d->module == body->module && ms_span_starts_with(ms_string_span(&d->message), ms_strbuild_span(&reused));
      ms_strbuild_free(&reused);
      if (match) return true;
    }
    if (!body->quiet) {
      const char *extra = ms_span_is_text(name, "String")
                            ? "; make text with interpolation f\"{value}\" or value.to_string()"
                            : ms_span_is_text(name, "Int")
                                  ? "; parse text with text.parse_int() (Int?); Float has truncate_to_int()"
                                  : ms_span_is_text(name, "Float")
                                        ? "; convert an Int with value.to_float(); parse text with text.parse_float() (Float?)" : "";
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                       "this type has no source constructor: %S is built in; write a literal or call a standard function that returns it%s",
                       name, extra);
    }
    return true;
  }
  return false;
}

/* ---- nullable flow rewrites ---- */

static bool slice(const Body *body, const MsExpr *expr, MsSpan *out) {
  const MsPos start = ms_expr_start(expr);
  return expr->end.offset > start.offset && ms_span_slice(body->source, start.offset, expr->end.offset, out);
}

static bool narrowed_name(const Body *body, const MsExpr *expr) {
  if (expr->kind != MS_E_NAME) return false;
  const MsLocal *local = body_find_local(body, expr->u.sym);
  return local != NULL && local->narrowed != MS_TY_NONE;
}

bool body_redundant_or(Body *body, const MsExpr *expr) {
  const MsExpr *e = expr->u.bin.left;
  while (e->kind == MS_E_MEMBER || e->kind == MS_E_CALL) e = e->kind == MS_E_MEMBER ? e->u.member.left : e->u.call.callee;
  if (!narrowed_name(body, e)) return false;
  if (!body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "the left of `or` is never null here, so the right is never used; write the left alone");
    MsSpan written = {0};
    if (slice(body, expr->u.bin.left, &written)) {
      MsStrBuild fix = ms_strbuild_new();
      ms_strbuild_append(&fix, written);
      ms_check_attach_fix(body->program, ms_expr_start(expr), expr->end, ms_strbuild_finish(&fix));
    }
  }
  return true;
}

void body_report_if_unwrap(Body *body, const MsStmt *stmt) {
  const MsPattern *binding = stmt->u.branch.binding;
  if (body->quiet || stmt->u.branch.is_mutable) return;
  ms_check_reportf(body->program, body->module, stmt->pos, MS_CHECK_TYPE,
                   "a nullable is tested with `!= null`, not unwrapped by `if v := x`; "
                   "write `v := x` and then `if v != null { ... }`");
  const MsExpr *cond = stmt->u.branch.cond;
  MsSpan written = {0};
  if (binding->kind != MS_P_NAME || stmt->pos.offset >= binding->pos.offset || cond->end.offset <= binding->pos.offset ||
      !ms_span_slice(body->source, binding->pos.offset, cond->end.offset, &written)) return;
  size_t line = stmt->pos.offset;
  while (line > 0 && body->source.ptr[line - 1] != '\n') line--;
  for (size_t at = line; at < stmt->pos.offset; at++) if (!ms_ascii_is_blank(body->source.ptr[at])) return;
  MsStrBuild fix = ms_strbuild_new();
  ms_strbuild_append(&fix, written);
  ms_strbuild_append_text(&fix, "\n");
  MsSpan indent = {0};
  if (ms_span_slice(body->source, line, stmt->pos.offset, &indent)) ms_strbuild_append(&fix, indent);
  ms_strbuild_append_text(&fix, "if ");
  ms_strbuild_append(&fix, ms_names_span(body->program->names, binding->u.name));
  ms_strbuild_append_text(&fix, " != null");
  ms_check_attach_fix(body->program, stmt->pos, cond->end, ms_strbuild_finish(&fix));
}

void body_deny_opaque_build(Body *body, const MsExpr *call, const Target *target) {
  if (target->nominal == MS_TY_NONE) return;
  if (target->ref.kind != MS_REF_CASE) {
    (void)body_opaque_deniedf(body, call->pos, target->nominal, MS_CODE(3000, 9), "it cannot be constructed here");
    return;
  }
  const MsExpr *callee = call->u.call.callee;
  (void)body_opaque_deniedf(body, call->pos, target->nominal, MS_CHECK_TYPE, "case %N cannot be built here",
                            callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym);
}

void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound, MsInstance *out) {
  const MsTyTable *types = &program->types;
  MsStrBuild list = ms_strbuild_new(), parts = ms_strbuild_new(), text = ms_strbuild_new();
  size_t missing = 0;
  for (size_t i = 0; i < count; i++) {
    const MsSpan var = ms_names_span(program->names, ms_ty_row(types, vars[i])->name);
    if (i > 0) ms_strbuild_append_text(&parts, ", ");
    if (bound[i] != MS_TY_NONE) { ms_ty_show(&parts, program->names, types, bound[i]); continue; }
    ms_strbuild_append(&parts, var);
    ms_ty_list_push(&out->unbound, vars[i]);
    if (missing++ > 0) ms_strbuild_append_text(&list, ", ");
    ms_strbuild_append(&list, var);
  }
  for (size_t i = 0; i < count; i++) ms_ty_list_push(&out->args, bound[i]);
  ms_check_appendf(program, &text,
                   "cannot infer type %s %S for %S; write %S[%S](...) with %s %S; call "
                   "arguments and the expected result must determine every type parameter",
                   missing == 1 ? "argument" : "arguments", ms_strbuild_span(&list), name, name, ms_strbuild_span(&parts),
                   missing == 1 ? "an explicit type for" : "explicit types for", ms_strbuild_span(&list));
  ms_strbuild_free(&list); ms_strbuild_free(&parts);
  out->message = ms_strbuild_finish(&text);
  out->code = MS_CODE(3080, 1);
}

bool body_report_callback_arity(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual) {
  const MsTyTable *types = &body->program->types;
  if (ms_ty_kind(types, param) != MS_TY_FUNCTION || ms_ty_kind(types, actual) != MS_TY_FUNCTION ||
      !body_mentions_vars(types, param, &target->vars) || ms_ty_param_count(types, param) == ms_ty_param_count(types, actual)) return false;
  if (!body->quiet) {
    const size_t have = ms_ty_param_count(types, actual), want = ms_ty_param_count(types, param);
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_printf(&text, "callback mismatch: the function takes %zu parameter%s but this position expects %zu; "
                              "pass a function with %zu parameter%s, or wrap it in a closure that supplies the rest",
                       have, have == 1 ? "" : "s", want, want, want == 1 ? "" : "s");
    ms_check_report(body->program, body->module, value->pos, MS_CODE(3000, 18), ms_strbuild_finish(&text));
  }
  return true;
}

static bool cr_head_differs(const MsTyTable *types, MsTy pattern, MsTy actual) {
  if (ms_ty_kind(types, pattern) == MS_TY_VARIABLE || ms_ty_kind(types, pattern) == MS_TY_CONTRACT ||
      actual == MS_TY_NONE || ms_ty_is_invalid(types, actual) || ms_ty_kind(types, actual) == MS_TY_VARIABLE) return false;
  const MsTyRow *want = ms_ty_row(types, pattern), *have = ms_ty_row(types, actual);
  return want->kind != have->kind || want->id != have->id;
}

bool body_report_shape_mismatch(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual) {
  const MsTyTable *types = &body->program->types;
  if (!body_mentions_vars(types, param, &target->vars) || body_is_none_name(body, value) || ms_ty_has_invalid(types, actual)) return false;
  const bool is_pfn = ms_ty_kind(types, param) == MS_TY_FUNCTION, is_afn = ms_ty_kind(types, actual) == MS_TY_FUNCTION;
  const bool fn_res = is_pfn && is_afn && ms_ty_param_count(types, param) == ms_ty_param_count(types, actual) &&
                      ms_ty_is(types, ms_ty_result(types, param), MS_BUILTIN_Result) &&
                      cr_head_differs(types, ms_ty_result(types, param), ms_ty_result(types, actual));
  const bool bad_shape = !fn_res && !is_pfn && !ms_ty_is(types, param, MS_BUILTIN_Nullable) &&
                         cr_head_differs(types, param, actual) && !is_afn;
  if (!fn_res && !bad_shape) return false;
  if (!body->quiet) {
    if (fn_res) {
      const MsTy wanted = ms_ty_result(types, param);
      ms_check_reportf(body->program, body->module, value->pos, MS_CODE(3000, 18),
                       "the callback returns %T, but this parameter needs a function returning %T%s",
                       ms_ty_result(types, actual), wanted,
                       ms_ty_is(types, wanted, MS_BUILTIN_Result)
                           ? "; a Result-returning callback reports failure as a value, so wrap the value in ok(...), e.g. () => ok(value)" : "");
    } else {
      ms_check_reportf(body->program, body->module, value->pos, MS_CODE(3001, 1),
                       "expected %T, found %T; the argument must be a %T, and the type variables are inferred from it",
                       param, actual, param);
    }
    const MsExpr *res = value->kind == MS_E_LAMBDA && value->u.lambda.body.len == 1 &&
                                (value->u.lambda.body.ptr[0]->kind == MS_S_CALL || value->u.lambda.body.ptr[0]->kind == MS_S_RETURN)
                            ? value->u.lambda.body.ptr[0]->u.expr : NULL;
    const MsSpan source = body->program->modules.ptr[body->module].source;
    const MsPos from = res != NULL ? ms_expr_start(res) : (MsPos){0};
    if (res != NULL && is_pfn && ms_ty_is(types, ms_ty_result(types, param), MS_BUILTIN_Result) &&
        res->end.offset > from.offset && res->end.offset <= source.len) {
      MsStrBuild fix = ms_strbuild_new();
      ms_check_appendf(body->program, &fix, "ok(%S)", ms_span_of(source.ptr + from.offset, res->end.offset - from.offset));
      ms_check_attach_fix(body->program, from, res->end, ms_strbuild_finish(&fix));
    }
  }
  return true;
}
