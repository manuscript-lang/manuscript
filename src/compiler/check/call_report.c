/* compiler/check/call_report.c: the diagnostics of matching a call's arguments to the callee's parameters.
 *
 * A positional argument beyond the last parameter, a label that names no parameter, a label that names a
 * parameter twice, and a parameter left without an argument. The unmatched arguments are still typed so their
 * own diagnostics and facts exist. */
#include "compiler/check/body.h"
#include "base/chars.h"
#include "compiler/check/check_internal.h"
#include "compiler/syntax/walk.h"

#include <string.h>

static MsPos advance(MsPos pos, size_t bytes) {
  return (MsPos){pos.offset + (uint32_t)bytes, pos.line, pos.column + (uint32_t)bytes};
}

static void report_text(Body *body, MsPos pos, size_t length, MsStrBuild *text) {
  ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(text));
  if (length != 0) {
    ms_check_attach_end(body->program, advance(pos, length));
  }
}

MsName target_param_name(const Body *body, const Target *target, size_t index) {
  const MsParams *declared = target->ast != NULL ? target->ast : target->names;
  return declared != NULL && index < declared->len ? declared->ptr[index]->name
                                                   : ms_ty_params(&body->program->types, target->sig)[index].name;
}

bool target_positional(const Body *body, const Target *target, size_t index) {
  /* A lambda or method value keeps its parameters' names (the local's `ast`); any other function value has none. */
  const bool value = target->ast == NULL && target->names == NULL && (target->ref.kind == MS_REF_LOCAL || target->ref.kind == MS_REF_PARAM ||
                                             target->ref.kind == MS_REF_NONE);
  return value || (ms_ty_params(&body->program->types, target->sig)[index].flags & MS_PARAM_POSITIONAL) != 0;
}

static MsSpan param_name(const Body *body, const Target *target, size_t index) {
  return ms_names_span(body->program->names, target_param_name(body, target, index));
}

/* `T`, with a type variable no argument fixed yet written `_`. */
static void append_param_type(Body *body, MsStrBuild *out, MsTy ty) {
  MsStrBuild shown = ms_strbuild_new();
  ms_ty_show(&shown, body->program->names, &body->program->types, ty);
  const MsSpan text = ms_strbuild_span(&shown);
  MsSpan rest = text;
  size_t at = 0;
  while (ms_span_find(rest, ms_span_of_text("<invalid>"), &at) || ms_span_find(rest, ms_span_of_text("<unknown>"), &at)) {
    ms_strbuild_append(out, (MsSpan){rest.ptr, at});
    ms_strbuild_append_text(out, "_");
    rest = (MsSpan){rest.ptr + at + 9, rest.len - at - 9};
  }
  ms_strbuild_append(out, rest);
  ms_strbuild_free(&shown);
}

/* `; function values take positional arguments (T, U), so pass them without labels`, a near miss, or the names. */
static void unknown_hint(Body *body, const Target *target, MsSpan name, MsStrBuild *out) {
  const MsTyTable *types = &body->program->types;
  const size_t count = ms_ty_param_count(types, target->sig);
  MsSpanList names = {0};
  bool all_positional = count != 0;
  for (size_t index = 0; index < count; index++) {
    ms_span_list_push(&names, param_name(body, target, index));
    all_positional = all_positional && target_positional(body, target, index);
  }
  if (all_positional) {
    ms_strbuild_append_text(out, "; function values take positional arguments (");
    for (size_t index = 0; index < count; index++) {
      ms_strbuild_append_text(out, index != 0 ? ", " : "");
      append_param_type(body, out, ms_ty_params(types, target->sig)[index].ty);
    }
    ms_strbuild_append_text(out, "), so pass them without labels");
  } else if (!ms_suggest_did_you_mean(out, name, &names)) {
    if (count == 0) {
      ms_strbuild_append_text(out, "; this call takes no arguments");
    } else {
      ms_strbuild_append_text(out, "; parameters");
      ms_strbuild_append_text(out, target->name.len != 0 ? " of " : "");
      ms_strbuild_append(out, target->name);
      ms_strbuild_append_text(out, ": ");
      ms_suggest_list(out, &names, 12);
    }
  }
  ms_span_list_free(&names);
}

static void report_extra(Body *body, const Target *target, const MsExpr *call, const MsArg *arg, bool *hinted) {
  const MsExpr *callee = call->u.call.callee;
  const bool get = callee->kind == MS_E_MEMBER &&
                   ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "get");
  if (get && !*hinted) {
    *hinted = true;
    ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                     "too many positional arguments; `get` takes no fallback, write `get_or` to supply one; did you mean 'get_or'?");
    ms_check_attach_end(body->program, advance(call->pos, 3));
  } else if (!*hinted) {
    ms_check_reportf(body->program, body->module, arg->pos, MS_CHECK_TYPE,
                     "too many positional arguments; every parameter is already supplied, so remove this argument");
  }
  (void)target;
}

static void report_labelled(Body *body, const Target *target, const MsArg *arg, ArgState state) {
  const MsSpan name = ms_names_span(body->program->names, arg->name);
  if (state == ARG_DUPLICATE) {
    ms_check_reportf(body->program, body->module, arg->pos, MS_CHECK_TYPE,
                     "duplicate argument %S; pass each argument once", name);
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "unknown argument %S", name);
  unknown_hint(body, target, name, &text);
  report_text(body, arg->pos, 0, &text);
  ms_strbuild_free(&text);
}

/* Whether a call may leave `param` out: it has a default, or its type is optional (a `T?` parameter defaults to none). */
bool body_param_omittable(const Body *body, const MsParam *param) {
  if (param->def != NULL) {
    return true;
  }
  const MsTypeRef *ty = param->ty;
  if (ty != NULL && ty->kind == MS_TYPE_ARRAY) {
    return true;
  }
  return ty != NULL && ty->kind == MS_TYPE_NAMED && ty->args.len == 1 &&
         ms_span_is_text(ms_names_span(body->program->names, ty->name), "Nullable");
}

/* A parameter a call may leave out: lifted, declared with a default, or the only payload of a case, a Void. */
static bool omittable(const Body *body, const Target *target, const MsTyParam *param, size_t index) {
  const MsTyTable *types = &body->program->types;
  const MsParams *declared = target->ast != NULL ? target->ast : target->names;
  const bool void_payload = target->ref.kind == MS_REF_CASE && ms_ty_param_count(types, target->sig) == 1 &&
                            (ms_ty_is(types, param->ty, MS_BUILTIN_Void) || ms_ty_kind(types, param->ty) == MS_TY_VARIABLE);
  const bool c_field = target->ref.kind == MS_REF_TYPE && body_is_c_struct(body, ms_ty_result(types, target->sig));
  return void_payload || c_field || (param->flags & MS_PARAM_LIFTED) != 0 ||
         (declared != NULL ? index < declared->len && body_param_omittable(body, declared->ptr[index])
                           : ms_ty_is(types, param->ty, MS_BUILTIN_Nullable));
}

static void report_missing(Body *body, const Target *target, const MsExpr *call, const Matched *matched, size_t index) {
  const MsTyParam *param = &ms_ty_params(&body->program->types, target->sig)[index];
  /* the type as far as the other arguments fix it, a type argument nothing fixed yet written `_` */
  const MsTy shown = matched->bound != NULL && target->vars.len != 0
                         ? ms_ty_subst(&body->program->types, param->ty, target->vars.ptr, matched->bound, target->vars.len)
                         : param->ty;
  if ((shown == MS_TY_NONE || ms_ty_has_variable(&body->program->types, shown)) && target->vars.len != 0) {
    return; /* a type argument nothing fixes is reported as one that cannot be inferred */
  }
  MsStrBuild text = ms_strbuild_new();
  const bool positional = target_positional(body, target, index);
  if (positional) {
    ms_check_appendf(body->program, &text, "missing argument %zu: ", index + 1);
  } else {
    ms_check_appendf(body->program, &text, "missing argument %S: ", param_name(body, target, index));
  }
  append_param_type(body, &text, shown);
  if (target->name.len != 0) {
    ms_check_appendf(body->program, &text, " in call to %S", target->name);
  }
  if (positional) {
    ms_strbuild_append_text(&text, "; pass it positionally, without a label");
  } else {
    ms_check_appendf(body->program, &text, "; add '%S: <", param_name(body, target, index));
    append_param_type(body, &text, shown);
    ms_strbuild_append_text(&text, ">'");
  }
  report_text(body, call->pos, 0, &text);
  ms_strbuild_free(&text);
}

/* `Bytes(values)` declares no parameter, yet its single positional argument is a list of bytes or ints. */
static bool is_bytes_list(Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_kind(types, ty) == MS_TY_INVALID || !ms_ty_is(types, ty, MS_BUILTIN_List) ||
      ms_ty_arg_count(types, ty) != 1) {
    return false;
  }
  const MsTy elem = ms_ty_args(types, ty)[0];
  return ms_ty_kind(types, elem) == MS_TY_INVALID || ms_ty_is(types, elem, MS_BUILTIN_UInt8) ||
         ms_ty_is(types, elem, MS_BUILTIN_Int);
}

static MsTy bytes_values(Body *body, const Target *target) {
  if (!ms_ty_is(&body->program->types, target->nominal, MS_BUILTIN_Bytes)) {
    return MS_TY_NONE;
  }
  const MsTy octet = body_primitive(body, MS_BUILTIN_UInt8);
  return body_std_type(body, "List", &octet, 1);
}

void body_report_arguments(Body *body, const Target *target, const MsExpr *call, const Matched *matched) {
  const bool report = !body->quiet;
  const MsTy bytes_list = bytes_values(body, target);
  bool hinted = false;
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at];
    const ArgState state = (ArgState)matched->state[at];
    if (state == ARG_MATCHED) {
      continue;
    }
    const bool bytes_arg = bytes_list != MS_TY_NONE && at == 0 &&
                           (!arg->has_name || ms_span_is_text(ms_names_span(body->program->names, arg->name), "values"));
    if (!report || bytes_arg) {
      (void)state;
    } else if (state == ARG_EXTRA) {
      report_extra(body, target, call, arg, &hinted);
    } else {
      report_labelled(body, target, arg, state);
    }
    const bool empty = (arg->value->kind == MS_E_LIST && arg->value->u.list.len == 0) ||
                       (arg->value->kind == MS_E_MAP && arg->value->u.map.len == 0);
    const bool quiet = body->quiet;
    body->quiet = quiet || empty;
    const MsTy got = body_expr(body, arg->value, bytes_arg ? bytes_list : MS_TY_NONE);
    body->quiet = quiet;
    if (report && bytes_arg && !empty && got != MS_TY_NONE && ms_ty_kind(&body->program->types, got) != MS_TY_INVALID &&
        !is_bytes_list(body, got)) {
      ms_check_reportf(body->program, body->module, arg->value->pos, MS_CHECK_TYPE,
                       "expected List[UInt8] or List[Int], found %T (in argument of Bytes)%s",
                       got,
                       ms_ty_is(&body->program->types, got, MS_BUILTIN_String)
                           ? "; to encode a String as UTF-8 bytes, call `.to_bytes()`"
                           : "");
    }
  }
  const MsTyTable *types = &body->program->types;
  for (size_t index = 0; index < matched->count; index++) {
    const MsTyParam *param = &ms_ty_params(types, target->sig)[index];
    const MsTyKind kind = ms_ty_kind(types, param->ty);
    /* a label that names the parameter counts as supplying it even when the label is rejected; a function value's
     * parameters have no names (the type keeps whichever signature it was first built from), so no label names one */
    bool named = false;
    const bool positional = target_positional(body, target, index);
    for (uint32_t at = 0; !positional && at < call->u.call.args.len; at++) {
      named = call->u.call.args.ptr[at].has_name && call->u.call.args.ptr[at].name == target_param_name(body, target, index);
      if (named) {
        break;
      }
    }
    if (report && !named && matched->slot[index] < 0 && param->ty != MS_TY_NONE && kind != MS_TY_INVALID && !omittable(body, target, param, index)) {
      report_missing(body, target, call, matched, index);
    }
  }
}

void body_argument_context(Body *body, const Target *target, size_t index, MsStrBuild *context) {
  if (target->name.len == 0) {
    return;
  }
  ms_check_appendf(body->program, context, "argument '%N' of %S", target_param_name(body, target, index),
                   target->name);
}

bool body_only_callback_diagnostics(const MsCheckProgram *program, size_t before) {
  for (size_t index = before; index < program->diagnostics.len; index++) {
    const MsSpan message = ms_string_span(&program->diagnostics.ptr[index].message);
    if (!ms_span_starts_with_text(message, "cannot infer callback parameter") &&
        !ms_span_starts_with_text(message, "unknown argument ") &&
        !ms_span_starts_with_text(message, "unknown type ")) {
      return false;
    }
  }
  return true;
}

static bool uninferable(const Body *body, const MsInstance *instance, const MsTy *arg_tys, const Matched *matched,
                        size_t before, MsTy callee) {
  const size_t count = matched->count;
  const MsSpan message = ms_string_span(&instance->message);
  const MsTyTable *types = &body->program->types;
  size_t found = 0;
  const bool unmet_bound = ms_span_find(message, ms_span_of_text(" does not satisfy "), &found) ||
                           ms_span_find(message, ms_span_of_text(" is not a member of the type set "), &found);
  if (body->quiet ||
      !(unmet_bound || ms_span_starts_with_text(message, "cannot infer type argument")) ||
      !body_only_callback_diagnostics(body->program, before) || ms_ty_has_invalid(types, body->result) ||
      ms_ty_has_invalid(types, callee)) {
    return false;
  }
  if (body->program->diagnostics.len > before) {
    return true;
  }
  for (size_t index = 0; index < count; index++) {
    if (matched->slot[index] >= 0 && ms_ty_has_invalid(types, arg_tys[index])) {
      return false;
    }
  }
  return true;
}

static void report_uninferred(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance) {
  if (!target->constructor || instance->unbound.len == 0) {
    ms_check_report(body->program, body->module, call->pos, MS_CHECK_TYPE,
                    ms_string_from_span(ms_string_span(&instance->message)));
    return;
  }
  for (size_t index = 0; index < instance->unbound.len; index++) {
    ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                     "cannot infer constructor type argument %N; write the type arguments, e.g. Box[Int](...), or annotate the binding",
                     ms_ty_row(&body->program->types, instance->unbound.ptr[index])->name);
  }
}

void body_report_own_variables(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance,
                               size_t before) {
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
  if (body->quiet || slot < 0) {
    return;
  }
  const MsArg *arg = &call->u.call.args.ptr[slot];
  const MsTy param = ms_ty_params(&body->program->types, target->sig)[instance->conflict].ty;
  bool bare = false;
  for (size_t at = 0; at < target->vars.len; at++) {
    bare = bare || target->vars.ptr[at] == param;
  }
  /* A number literal and a non-number argument of one variable: the literal is the number, so the other argument is the
   * mismatch (`0.."x"` expects an Int where "x" stands), reported as an assignment, not as a conflict. */
  bool beside_literal = false;
  for (size_t at = 0; bare && at < matched->count; at++) {
    const bool other = at != instance->conflict && matched->slot[at] >= 0 &&
                       ms_ty_params(&body->program->types, target->sig)[at].ty == param;
    beside_literal = beside_literal || (other && call->u.call.args.ptr[matched->slot[at]].value->kind == MS_E_NUMBER);
  }
  const MsBuiltin shown = ms_ty_builtin(&body->program->types, arg_tys[instance->conflict]);
  const bool number = ms_builtin_is_int(shown) || ms_builtin_is_float(shown);
  if (!(bare && (arg->value->kind == MS_E_NUMBER || (beside_literal && !number)))) {
    ms_check_report(body->program, body->module, arg->pos, MS_CHECK_TYPE,
                    ms_string_from_span(ms_string_span(&instance->message)));
  }
  for (size_t index = before; index < body->program->diagnostics.len; index++) {
    if (body->program->diagnostics.ptr[index].pos.offset == arg->value->pos.offset) {
      return;
    }
  }
  const MsTy wanted = ms_ty_subst(&body->program->types, param, target->vars.ptr, instance->args.ptr, target->vars.len);
  MsStrBuild context = ms_strbuild_new();
  body_argument_context(body, target, instance->conflict, &context);
  body_check_assignable(body, arg->value, arg_tys[instance->conflict], wanted, ms_strbuild_span(&context));
  ms_strbuild_free(&context);
}

bool body_report_inference_failure(Body *body, const MsExpr *call, const Target *target, const MsInstance *instance,
                                   const MsTy *written, const Matched *matched, MsTy expected,
                                   size_t diagnostics_before, MsTy *partial) {
  if ((expected != MS_TY_NONE && ms_ty_has_invalid(&body->program->types, expected)) ||
      !uninferable(body, instance, written, matched, diagnostics_before, target->sig)) {
    return false;
  }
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
  for (uint32_t index = 0; index < call->u.call.args.len; index++) {
    (void)body_expr(body, call->u.call.args.ptr[index].value, MS_TY_NONE);
  }
}

bool body_report_optional_some(Body *body, const MsExpr *call, const Target *target) {
  const MsExpr *callee = call->u.call.callee;
  if (target->ref.kind != MS_REF_CASE || callee->kind != MS_E_NAME ||
      !ms_span_is_text(ms_names_span(body->program->names, callee->u.sym), "some") ||
      !ms_ty_is(&body->program->types, target->ref.owner, MS_BUILTIN_Nullable)) {
    return false;
  }
  check_ignored_args(body, call);
  if (!body->quiet) {
    ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                     "there is no some(...); a plain value converts where a T? is "
                     "expected, so pass it directly, or annotate the binding, e.g. "
                     "x Int? := 5");
  }
  return true;
}

bool body_report_call_fallback(Body *body, const MsExpr *call, const Target *target) {
  MsTyTable *types = &body->program->types;
  if (target->sig != MS_TY_NONE && !ms_ty_is_invalid(types, target->sig) && ms_ty_kind(types, target->sig) != MS_TY_FUNCTION) {
    check_ignored_args(body, call);
    if (!body->quiet) {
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
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                       "%T is an interface and cannot be constructed; a type whose methods match %T passes wherever %T is expected, so pass the value directly",
                       shown, shown, shown);
    }
    return true;
  }
  const MsExpr *callee = call->u.call.callee;
  const MsSymbol *symbol = callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) == NULL
                               ? body_find_symbol(body, callee->u.sym)
                               : NULL;
  if (symbol != NULL && symbol->decl != NULL && symbol->decl->kind == MS_D_CONST) {
    check_ignored_args(body, call);
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                       "%N is a constant, not a function; remove the parentheses and write %N",
                       callee->u.sym, callee->u.sym);
    }
    return true;
  }
  if (callee->kind == MS_E_NAME && body_find_local(body, callee->u.sym) == NULL && symbol == NULL &&
      ms_builtin_primitive(ms_names_span(body->program->names, callee->u.sym)) != MS_BUILTIN_NONE) {
    const MsSpan name = ms_names_span(body->program->names, callee->u.sym);
    for (size_t index = 0; index < body->program->diagnostics.len; index++) {
      const MsCheckDiag *diag = &body->program->diagnostics.ptr[index];
      const MsSpan message = ms_string_span(&diag->message);
      MsStrBuild reused = ms_strbuild_new();
      ms_check_appendf(body->program, &reused, "duplicate or intrinsic name %S;", name);
      const bool match = diag->module == body->module && ms_span_starts_with(message, ms_strbuild_span(&reused));
      ms_strbuild_free(&reused);
      if (match) {
        return true;
      }
    }
    if (!body->quiet) {
      const char *extra = ms_span_is_text(name, "String")
                            ? "; make text with interpolation f\"{value}\" or value.to_string()"
                            : ms_span_is_text(name, "Int")
                                  ? "; parse text with text.parse_int() (Int?); Float has truncate_to_int()"
                                  : ms_span_is_text(name, "Float")
                                        ? "; convert an Int with value.to_float(); parse text with parse_float (import parse_float from \"@std/math/math.ms\")"
                                        : "";
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                       "this type has no source constructor: %S is built in; write a literal or call a standard function that returns it%s",
                       name, extra);
    }
    return true;
  }
  return false;
}

/* ---- removed nullable methods and flow rewrites ---- */

typedef enum Removed { REMOVED_NONE, REMOVED_IS_NULL, REMOVED_IS_PRESENT, REMOVED_OR, REMOVED_OR_CALL, REMOVED_UNWRAP, REMOVED_OK_OR, REMOVED_GET } Removed;

static Removed removed_kind(MsSpan name, size_t nargs) {
  static const struct {
    const char *name;
    uint8_t nargs;
    Removed kind;
  } k_removed[] = {
      {"is_none", 0, REMOVED_IS_NULL},     {"is_some", 0, REMOVED_IS_PRESENT},
      {"get_or", 1, REMOVED_OR},           {"get", 1, REMOVED_OR},
      {"get_or_else", 1, REMOVED_OR_CALL}, {"or_else", 1, REMOVED_OR_CALL},
      {"map", 1, REMOVED_UNWRAP},          {"and_then", 1, REMOVED_UNWRAP},
      {"ok_or_else", 1, REMOVED_UNWRAP},   {"get", 0, REMOVED_GET},
      {"ok_or", 1, REMOVED_OK_OR},
  };
  for (size_t i = 0; i < sizeof k_removed / sizeof k_removed[0]; i++) {
    if (k_removed[i].nargs == nargs && ms_span_is_text(name, k_removed[i].name)) {
      return k_removed[i].kind;
    }
  }
  return REMOVED_NONE;
}

static bool slice(const Body *body, const MsExpr *expr, MsSpan *out) {
  const MsPos start = ms_expr_start(expr);
  return expr->end.offset > start.offset && ms_span_slice(body->source, start.offset, expr->end.offset, out);
}

static bool ends_with(MsSpan source, size_t end, const char *word) {
  const MsSpan expected = ms_span_of_text(word);
  return end >= expected.len && end <= source.len &&
         ms_span_equal((MsSpan){source.ptr + end - expected.len, expected.len}, expected);
}

static bool stands_alone(const Body *body, const MsExpr *call, MsPos start) {
  const MsSpan source = body->source;
  size_t before = start.offset;
  while (before > 0 && ms_ascii_is_blank(source.ptr[before - 1])) {
    before--;
  }
  size_t after = call->end.offset;
  while (after < source.len && ms_ascii_is_blank(source.ptr[after])) {
    after++;
  }
  const bool open = before == 0 || source.ptr[before - 1] == '\n' || source.ptr[before - 1] == '(' ||
                    source.ptr[before - 1] == ',' || source.ptr[before - 1] == ':' || (source.ptr[before - 1] == '=' && before >= 2 && (source.ptr[before - 2] == ':' || ms_ascii_is_blank(source.ptr[before - 2]))) ||
                    ends_with(source, before, "if") || ends_with(source, before, "while") || ends_with(source, before, "return");
  const bool close = after >= source.len || source.ptr[after] == '\n' || source.ptr[after] == ':' ||
                     source.ptr[after] == ')' || source.ptr[after] == ',';
  return open && close;
}

static bool written_receiver(const Body *body, const MsExpr *receiver, MsSpan name, MsSpan *text, MsPos *start,
                             bool *atomic) {
  const MsSpan source = body->source;
  *start = ms_expr_start(receiver);
  size_t begin = start->offset;
  size_t end = receiver->end.offset;
  *atomic = body_expr_is_atomic(receiver);
  if (end > source.len) {
    return false;
  }
  for (;;) {
    size_t before = begin;
    while (before > 0 && ms_ascii_is_blank(source.ptr[before - 1])) {
      before--;
    }
    size_t after = end;
    while (after < source.len && ms_ascii_is_blank(source.ptr[after])) {
      after++;
    }
    if (before == 0 || after >= source.len || source.ptr[before - 1] != '(' || source.ptr[after] != ')') {
      break;
    }
    start->column -= (uint32_t)(begin - (before - 1));
    begin = before - 1;
    end = after + 1;
    start->offset = (uint32_t)begin;
    *atomic = true;
  }
  size_t dot = end;
  while (dot < source.len && ms_ascii_is_blank(source.ptr[dot])) {
    dot++;
  }
  const bool member = dot + 1 + name.len <= source.len && source.ptr[dot] == '.' &&
                      ms_span_equal(ms_span_of(source.ptr + dot + 1, name.len), name);
  return member && end > begin && ms_span_slice(source, begin, end, text);
}

static void append_operand(MsStrBuild *out, MsSpan text, bool atomic) {
  const bool parens = !atomic;
  ms_strbuild_append_text(out, parens ? "(" : "");
  ms_strbuild_append(out, text);
  ms_strbuild_append_text(out, parens ? ")" : "");
}

static MsSpan lambda_body(const Body *body, const MsExpr *lambda, MsSpan text) {
  MsSpan none = {0};
  if (lambda->kind != MS_E_LAMBDA || lambda->u.lambda.params.len != 0 || text.len < 4) {
    return none;
  }
  size_t colon = 0;
  while (colon < text.len && text.ptr[colon] != ':') {
    if (text.ptr[colon] == '\n') {
      return none;
    }
    colon++;
  }
  size_t start = colon + 1;
  while (start < text.len && ms_ascii_is_blank(text.ptr[start])) {
    start++;
  }
  (void)body;
  return start < text.len ? (MsSpan){text.ptr + start, text.len - start} : none;
}

static bool fix_text(const Body *body, const MsExpr *call, Removed kind, const MsExpr *receiver, MsPos start,
                     MsSpan receiver_text, bool atomic, MsStrBuild *out) {
  (void)receiver;
  const bool bare = stands_alone(body, call, start) || kind == REMOVED_OK_OR;
  ms_strbuild_append_text(out, bare ? "" : "(");
  if (kind != REMOVED_OK_OR) {
    append_operand(out, receiver_text, atomic);
  }
  if (kind == REMOVED_OK_OR) {
    MsSpan arg_text = {0};
    if (!slice(body, call->u.call.args.ptr[0].value, &arg_text)) {
      return false;
    }
    ms_strbuild_append_text(out, "ok_or(");
    ms_strbuild_append(out, receiver_text);
    ms_strbuild_append_text(out, ", ");
    ms_strbuild_append(out, arg_text);
    ms_strbuild_append_text(out, ")");
    return true;
  }
  if (kind == REMOVED_GET) {
    ms_strbuild_append_text(out, " or panic(\"called get() on null\")");
  } else if (kind == REMOVED_IS_NULL || kind == REMOVED_IS_PRESENT) {
    ms_strbuild_append_text(out, kind == REMOVED_IS_NULL ? " == null" : " != null");
  } else {
    const MsExpr *arg = call->u.call.args.ptr[0].value;
    MsSpan arg_text = {0};
    if (!slice(body, arg, &arg_text)) {
      return false;
    }
    ms_strbuild_append_text(out, " or ");
    if (kind == REMOVED_OR_CALL) {
      const MsSpan inner = lambda_body(body, arg, arg_text);
      const bool plain = body_expr_is_atomic(arg);
      if (inner.len != 0) {
        ms_strbuild_append(out, inner);
      } else {
        ms_strbuild_append_text(out, plain ? "" : "(");
        ms_strbuild_append(out, arg_text);
        ms_strbuild_append_text(out, plain ? "()" : ")()");
      }
    } else {
      const bool wrap = !body_expr_is_atomic(arg) && (arg->kind != MS_E_BINARY || arg->op == MS_B_OR) &&
                        arg->kind != MS_E_NUMBER && arg->kind != MS_E_TEXT;
      ms_strbuild_append_text(out, wrap ? "(" : "");
      ms_strbuild_append(out, arg_text);
      ms_strbuild_append_text(out, wrap ? ")" : "");
    }
  }
  ms_strbuild_append_text(out, bare ? "" : ")");
  return true;
}

static const char *write_text(Removed kind) {
  static const char *const k_text[] = {
      [REMOVED_IS_NULL] = "x == null",
      [REMOVED_IS_PRESENT] = "x != null",
      [REMOVED_OR] = "x or d",
      [REMOVED_OR_CALL] = "x or compute()",
      [REMOVED_UNWRAP] = "if x != null { ... }` and use `x",
      [REMOVED_OK_OR] = "ok_or(x, cause)",
      [REMOVED_GET] = "if x != null { ... }` and use `x`, `x or d` for a fallback, or `x or panic(\"...\")",
  };
  return k_text[kind];
}

const char *body_removed_nullable_method(MsSpan name) {
  for (size_t nargs = 0; nargs < 3; nargs++) {
    const Removed kind = removed_kind(name, nargs);
    if (kind != REMOVED_NONE) {
      return write_text(kind);
    }
  }
  return NULL;
}

static void attach_removed_fix(Body *body, const MsExpr *call, Removed kind, const MsExpr *receiver, MsSpan name) {
  MsSpan receiver_text = {0};
  MsPos start = {0};
  bool atomic = false;
  MsStrBuild fix = ms_strbuild_new();
  if (kind != REMOVED_UNWRAP && written_receiver(body, receiver, name, &receiver_text, &start, &atomic) &&
      fix_text(body, call, kind, receiver, start, receiver_text, atomic, &fix)) {
    ms_check_attach_fix(body->program, start, call->end, ms_strbuild_finish(&fix));
  } else {
    ms_strbuild_free(&fix);
  }
}

void body_reject_nullable_method(Body *body, const MsExpr *call, const Target *target) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER || target->receiver == NULL || body->quiet) {
    return;
  }
  const MsTyTable *types = &body->program->types;
  const MsTy receiver = ms_facts_type(body->facts, target->receiver->id);
  if (ms_ty_unwrap_nullable(types, receiver) == MS_TY_NONE || body_use_is_narrowed(body, target->receiver)) {
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, callee->u.member.name);
  const Removed kind = removed_kind(name, call->u.call.args.len);
  if (kind == REMOVED_NONE) {
    return;
  }
  ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_TYPE,
                   "a nullable has no method `%S`; write `%s`", name, write_text(kind));
  attach_removed_fix(body, call, kind, target->receiver, name);
}

void body_fix_removed_nullable_call(Body *body, const MsExpr *call) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER || body->quiet) {
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, callee->u.member.name);
  const Removed kind = removed_kind(name, call->u.call.args.len);
  if (kind == REMOVED_NONE) {
    return;
  }
  body->quiet = true;
  const MsTy receiver = body_expr(body, callee->u.member.left, MS_TY_NONE);
  body->quiet = false;
  if (ms_ty_unwrap_nullable(&body->program->types, receiver) != MS_TY_NONE) {
    attach_removed_fix(body, call, kind, callee->u.member.left, name);
  }
}

static bool narrowed_name(const Body *body, const MsExpr *expr) {
  if (expr->kind != MS_E_NAME) {
    return false;
  }
  const MsLocal *local = body_find_local(body, expr->u.sym);
  return local != NULL && local->narrowed != MS_TY_NONE;
}

static void report_present(Body *body, const MsExpr *whole, const MsExpr *name, const char *what) {
  if (body->quiet) {
    return;
  }
  ms_check_reportf(body->program, body->module, whole->pos, MS_CHECK_TYPE,
                   "%N is present here, so %s; write %N", name->u.sym, what, name->u.sym);
  MsSpan written = {0};
  if (slice(body, name, &written)) {
    MsStrBuild fix = ms_strbuild_new();
    ms_strbuild_append(&fix, written);
    ms_check_attach_fix(body->program, ms_expr_start(whole), whole->end, ms_strbuild_finish(&fix));
  }
}

bool body_present_get(Body *body, const MsExpr *call, MsTy *result) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER || call->u.call.args.len != 0 || !narrowed_name(body, callee->u.member.left) ||
      !ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "get")) {
    return false;
  }
  *result = body_expr(body, callee->u.member.left, MS_TY_NONE);
  report_present(body, call, callee->u.member.left, "get() has nothing to unwrap");
  return true;
}

static bool reads_narrowed(const Body *body, const MsExpr *expr) {
  while (expr->kind == MS_E_MEMBER || expr->kind == MS_E_CALL) {
    expr = expr->kind == MS_E_MEMBER ? expr->u.member.left : expr->u.call.callee;
  }
  return narrowed_name(body, expr);
}

bool body_redundant_or(Body *body, const MsExpr *expr) {
  if (!reads_narrowed(body, expr->u.bin.left)) {
    return false;
  }
  if (body->quiet) {
    return true;
  }
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "the left of `or` is never null here, so the right is never used; write the left alone");
  MsSpan written = {0};
  if (slice(body, expr->u.bin.left, &written)) {
    MsStrBuild fix = ms_strbuild_new();
    ms_strbuild_append(&fix, written);
    ms_check_attach_fix(body->program, ms_expr_start(expr), expr->end, ms_strbuild_finish(&fix));
  }
  return true;
}

void body_report_if_unwrap(Body *body, const MsStmt *stmt) {
  const MsPattern *binding = stmt->u.branch.binding;
  if (body->quiet || stmt->u.branch.is_mutable) {
    return;
  }
  ms_check_reportf(body->program, body->module, stmt->pos, MS_CHECK_TYPE,
                   "a nullable is tested with `!= null`, not unwrapped by `if v := x`; "
                   "write `v := x` and then `if v != null { ... }`");
  const MsExpr *cond = stmt->u.branch.cond;
  MsSpan written = {0};
  if (binding->kind != MS_P_NAME || stmt->pos.offset >= binding->pos.offset || cond->end.offset <= binding->pos.offset ||
      !ms_span_slice(body->source, binding->pos.offset, cond->end.offset, &written)) {
    return;
  }
  size_t line = stmt->pos.offset;
  while (line > 0 && body->source.ptr[line - 1] != '\n') {
    line--;
  }
  for (size_t at = line; at < stmt->pos.offset; at++) {
    if (!ms_ascii_is_blank(body->source.ptr[at])) {
      return;
    }
  }
  MsStrBuild fix = ms_strbuild_new();
  ms_strbuild_append(&fix, written);
  ms_strbuild_append_text(&fix, "\n");
  MsSpan indent = {0};
  if (ms_span_slice(body->source, line, stmt->pos.offset, &indent)) {
    ms_strbuild_append(&fix, indent);
  }
  ms_strbuild_append_text(&fix, "if ");
  ms_strbuild_append(&fix, ms_names_span(body->program->names, binding->u.name));
  ms_strbuild_append_text(&fix, " != null");
  ms_check_attach_fix(body->program, stmt->pos, cond->end, ms_strbuild_finish(&fix));
}
