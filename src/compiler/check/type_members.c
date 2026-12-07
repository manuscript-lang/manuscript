/* compiler/check/type_members.c: the diagnostics of a member written after a type's name.
 *
 * `Type.Case` and `Type.Case(...)` name an enum case; anything else after a type's name (a static member, a case of
 * an interface or nullable, a member of a primitive) does not exist and is reported here, for the bare and the call
 * form alike. */
#include "compiler/check/body.h"
#include "compiler/check/check_internal.h"

/* `Type.name` or `Type.name(...)` where the type cannot have the case written: an interface, nullable, or a type with no
 * cases (the call form says it has no static members). Reports and returns true; false leaves the name to the caller. */
bool body_report_type_member(Body *body, MsPos pos, MsTy owner, MsName name, bool call) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, owner);
  const bool optional = ms_ty_is(types, owner, MS_BUILTIN_Nullable);
  const bool contract = ms_ty_kind(types, owner) == MS_TY_CONTRACT;
  /* a primitive (`Int.parse`) has no declaration, so no cases or static members either */
  const bool primitive = def == NULL && ms_builtin_primitive(ms_names_span(body->program->names, ms_ty_row(types, owner)->name)) != MS_BUILTIN_NONE;
  const bool bare = primitive || (call && def != NULL && def->cases.len == 0 && !contract && !optional);
  if (!optional && !contract && !bare) {
    return false;
  }
  if (!body_reports(body) || body->quiet) {
    return true;
  }
  if (optional) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "Nullable has no qualified cases; write null or the plain value where a T? is expected, and put the type on the binding, e.g. x Int? := null");
  } else if (contract) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%T is an interface, not an alternative; declare a concrete type with the methods %T lists, then construct that concrete type",
                     owner, owner);
  } else {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%T has no cases or static members, so `%T.%N%s does not exist; if %N is a module function, import it and call %N(...); if it is a method, call it on a value",
                     owner, owner, name, call ? "(...)`" : "`", name, name);
  }
  return true;
}

/* `Int.name` or `Int.name(...)`: `left` names a primitive type, which has no cases or static members. Reports and
 * returns true; false when `left` names no primitive. */
bool body_report_primitive_member(Body *body, const MsExpr *left, MsPos pos, MsName name, bool call) {
  const MsBuiltin builtin = ms_builtin_primitive(ms_names_span(body->program->names, left->u.sym));
  if (builtin == MS_BUILTIN_NONE) {
    return false;
  }
  const MsTy owner = body_primitive(body, builtin);
  body_set_type(body, left->id, owner);
  return body_report_type_member(body, pos, owner, name, call);
}

/* `Type.name` or `Type.name(...)` where the type has no such case: an enum lists its cases, any other type has none to
 * name. The bare form adds that a case with a payload needs the call. */
void body_report_unknown_case(Body *body, MsPos pos, MsName name, MsTy owner, bool call) {
  const MsDef *def = body_def(body, owner);
  if (!body_reports(body) || body->quiet || (call && (def == NULL || def->cases.len == 0))) {
    return;
  }
  if (def == NULL || def->cases.len == 0) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_RESOLUTION,
                     "%N has no member %N; a type name is followed only by an enum case",
                     ms_ty_row(&body->program->types, owner)->name, name);
    return;
  }
  MsSpanList names = {0};
  for (size_t index = 0; index < def->cases.len; index++) {
    ms_span_list_push(&names, ms_names_span(body->program->names, def->cases.ptr[index].name));
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "%s %N of %T; cases: ",
                   call ? "unknown alternative case" : "unknown or non-nullary alternative case", name, owner);
  ms_suggest_list(&text, &names, 12);
  if (!call) {
    ms_strbuild_append_text(&text, " (cases with payloads need call syntax)");
  }
  ms_check_report(body->program, body->module, pos, MS_CHECK_RESOLUTION, ms_strbuild_finish(&text));
  ms_span_list_free(&names);
}

/* An unapplied case whose type arguments nothing fixes: reported where the statement ends without them. */
void body_report_uninferred_case(Body *body, const MsExpr *expr, MsTy owner) {
  if (!body_reports(body) || body->quiet) {
    return;
  }
  const MsName type_name = ms_ty_row(&body->program->types, owner)->name;
  ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                   "cannot infer the type arguments of %N for this case; annotate the binding or write them, e.g. %N[Int].%N",
                   type_name, type_name, expr->u.member.name);
}
