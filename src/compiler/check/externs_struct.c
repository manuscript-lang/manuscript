/* compiler/check/externs_struct.c: the C struct declarations of @std/c.ms and user `extern type`s, split from externs.c. */
#include "compiler/check/body.h"
#include "compiler/check/call_internal.h"
#include "compiler/check/externs_shared.h"
#include "compiler/syntax/parse.h"


/* Whether C struct `ty` holds a struct of `target` by value, through its fields at any depth. A cycle that does not
 * reach `target` belongs to another struct, which reports it itself. */
static bool c_struct_holds(const Body *body, MsTy ty, const MsDef *target, const Within *up) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || !body_is_c_struct(body, ty)) {
    return false;
  }
  if (def == target) {
    return true;
  }
  for (const Within *at = up; at != NULL; at = at->up) {
    if (at->def == def) {
      return false;
    }
  }
  const Within here = {def, up};
  if (def->c_array_len > 0) {
    return c_struct_holds(body, def->c_array_elem, target, &here);
  }
  for (size_t index = 0; index < def->fields.len; index++) {
    if (c_struct_holds(body, def->fields.ptr[index].ty, target, &here)) {
      return true;
    }
  }
  return false;
}

bool body_c_array_info(const Body *body, MsTy ty, uint32_t *len, MsTy *elem) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE || def->c_array_len == 0) {
    return false;
  }
  if (len != NULL) {
    *len = def->c_array_len;
  }
  if (elem != NULL) {
    *elem = def->c_array_elem;
  }
  return true;
}

MsTy body_c_array_list_literal(Body *body, const MsExpr *expr, MsTy expected) {
  uint32_t len = 0;
  MsTy elem = MS_TY_NONE;
  if (!body_c_array_info(body, expected, &len, &elem)) {
    return MS_TY_NONE;
  }
  if (expr->u.list.len != len && body_reports(body) && !body->quiet) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_printf(&text, "fixed-size array ");
    ms_ty_show(&text, body->program->names, &body->program->types, expected);
    ms_strbuild_printf(&text, " expects %u elements, found %u", len, expr->u.list.len);
    externs_report(body, expr->pos, text);
  }
  for (uint32_t i = 0; i < expr->u.list.len; i++) {
    (void)body_expect(body, expr->u.list.ptr[i], elem, (MsSpan){0});
  }
  return expected;
}

bool body_c_array_call(Body *body, const MsExpr *call, MsTy *result) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsSpan mname = ms_names_span(body->program->names, callee->u.member.name);
  const bool is_len = ms_span_is_text(mname, "length");
  const bool is_set = ms_span_is_text(mname, MS_INDEX_SET);
  if (!is_len && !is_set) {
    return false;
  }
  const bool saved_quiet = body->quiet;
  body->quiet = true;
  const MsTy probe = body_expr(body, callee->u.member.left, MS_TY_NONE);
  body->quiet = saved_quiet;
  MsTy elem = MS_TY_NONE;
  if (!body_c_array_info(body, probe, NULL, &elem)) {
    return false;
  }
  (void)body_expr(body, callee->u.member.left, MS_TY_NONE);
  if (is_set) {
    if (body_reports(body) && !body->quiet) {
      const MsExpr *root = callee->u.member.left;
      MsExpr *container = NULL;
      MsExpr *key = NULL;
      while (root != NULL) {
        if (root->kind == MS_E_MEMBER) {
          root = root->u.member.left;
        } else if (ms_expr_index(root, &container, &key)) {
          root = container;
        } else {
          break;
        }
      }
      const MsLocal *local = root != NULL && root->kind == MS_E_NAME ? body_find_local(body, root->u.sym) : NULL;
      if (local == NULL || !local->is_var) {
        MsStrBuild text = ms_strbuild_new();
        if (local != NULL) {
          const MsSpan lname = ms_names_span(body->program->names, local->name);
          ms_strbuild_append_text(&text, "cannot assign through immutable binding ");
          ms_strbuild_append(&text, lname);
          ms_strbuild_append_text(&text, "; declare it with 'var ");
          ms_strbuild_append(&text, lname);
          ms_strbuild_append_text(&text, " = ...'");
        } else {
          ms_strbuild_append_text(&text, "cannot assign to element of a non-mutable fixed-size array");
        }
        externs_report(body, call->pos, text);
      }
    }
    if (call->u.call.args.len >= 2) {
      (void)body_expect(body, call->u.call.args.ptr[0].value, body_primitive(body, MS_BUILTIN_Int), (MsSpan){0});
      (void)body_expect(body, call->u.call.args.ptr[1].value, elem, (MsSpan){0});
    }
    *result = body_primitive(body, MS_BUILTIN_Void);
    return true;
  }
  if (call->u.call.args.len != 0 && body_reports(body) && !body->quiet) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "length() takes no arguments");
    externs_report(body, call->pos, text);
  }
  *result = body_primitive(body, MS_BUILTIN_Int);
  return true;
}

void body_check_c_struct(Body *body, const MsDecl *decl, const MsSymbol *symbol) {
  const MsDef *def = symbol != NULL && symbol->ty != MS_TY_NONE ? body_def(body, symbol->ty) : NULL;
  if (def == NULL || body->quiet || !body_reports(body)) {
    return;
  }
  if (decl->u.type.is_union && def->fields.len == 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "extern union ");
    ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
    ms_strbuild_append_text(&text, " must have at least one field");
    externs_report(body, decl->pos, text);
    return;
  }
  const MsTyTable *types = &body->program->types;
  for (size_t index = 0; index < def->fields.len && index < decl->u.type.fields.len; index++) {
    const MsParam *ast_field = decl->u.type.fields.ptr[index];
    const MsTy field = def->fields.ptr[index].ty;
    /* For `[N]T` fields (including nested `[M][N]T`), validate the innermost element type `T`. */
    MsTy checked_ty = field;
    while (body_c_array_info(body, checked_ty, NULL, &checked_ty)) {
    }
    if (checked_ty == MS_TY_NONE || ms_ty_is_invalid(types, checked_ty)) {
      continue;
    }
    if (ast_field->ty != NULL && ast_field->ty->is_ref) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "field ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, def->fields.ptr[index].name));
      ms_strbuild_append_text(&text, " of C struct ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
      ms_strbuild_append_text(&text, " borrows its value, which C cannot hold; store the value by copy or through a Ptr");
      externs_report(body, ast_field->pos, text);
      continue;
    }
    if (externs_is_raw_ptr(types, checked_ty)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "field ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, def->fields.ptr[index].name));
      ms_strbuild_append_text(&text, " of C struct ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
      ms_strbuild_append_text(&text, " has non-null pointer type ");
      ms_ty_show(&text, body->program->names, types, checked_ty);
      ms_strbuild_append_text(&text, "; zero-initialized C structs hold null, so write ");
      ms_ty_show(&text, body->program->names, types, checked_ty);
      ms_strbuild_append_byte(&text, '?');
      externs_report(body, ast_field->pos, text);
      continue;
    }
    if (body_is_c_struct(body, field) && c_struct_holds(body, field, def, NULL)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "C struct ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
      ms_strbuild_append_text(&text, " holds itself through field ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, def->fields.ptr[index].name));
      ms_strbuild_append_text(&text, ", so it would be infinitely large; hold the other struct through a Ptr");
      externs_report(body, ast_field->pos, text);
      continue;
    }
    if (externs_c_value(body, checked_ty) || body_is_c_struct(body, checked_ty)) {
      externs_check_nested_ptr(body, ast_field->pos, checked_ty);
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "field ");
    ms_strbuild_append(&text, ms_names_span(body->program->names, def->fields.ptr[index].name));
    ms_strbuild_append_text(&text, " of C struct ");
    ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
    ms_strbuild_append_text(&text, " has type ");
    externs_type_name(body, &text, checked_ty);
    ms_strbuild_append_text(&text, ", which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr "
                                   "and other C structs (extern types with fields)");
    externs_report(body, ast_field->pos, text);
  }
}
