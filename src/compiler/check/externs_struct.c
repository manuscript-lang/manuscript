/* compiler/check/externs_struct.c: the C struct declarations of @std/c.ms and user `extern type`s, split from externs.c. */
#include "compiler/check/body.h"
#include "compiler/syntax/parse.h"

typedef struct Within {
  const MsDef *def;
  const struct Within *up;
} Within;

static const uint32_t MAX_C_STRUCT_BYTES = 16;

bool body_is_c_struct(const Body *body, MsTy ty) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE) {
    return false;
  }
  if (def->c_array_len > 0) {
    return true;
  }
  if (def->symbol == 0) {
    return false;
  }
  const MsSymbol *symbol = &body->program->symbols.ptr[def->symbol];
  return ms_check_decl_is_c_struct(symbol->decl);
}

static uint32_t c_scalar_bytes(const Body *body, MsTy ty) {
  static const struct {
    const char *name;
    uint32_t bytes;
  } NARROW[] = {{"Bool", 1},  {"Int8", 1},   {"UInt8", 1},  {"Int16", 2},
                {"UInt16", 2}, {"Int32", 4}, {"UInt32", 4}, {"Float32", 4}};
  const MsSpan name = ms_names_span(body->program->names, ms_ty_row(&body->program->types, ty)->id);
  for (size_t index = 0; index < MS_COUNT_OF(NARROW); index++) {
    if (ms_span_is_text(name, NARROW[index].name)) {
      return NARROW[index].bytes;
    }
  }
  return 8; /* Int, Int64, UInt64, Float, Float64 and Ptr */
}

/* The C size of C value or C struct `ty` (`align` receives its alignment): each field at its natural alignment in
 * declaration order (or packed / union layout). Returns 0 when cyclic or holding a non-C field. */
static uint32_t c_size(const Body *body, MsTy ty, uint32_t *align, const Within *up) {
  if (!body_is_c_struct(body, ty)) {
    if (!externs_c_value(body, ty)) {
      return 0;
    }
    *align = c_scalar_bytes(body, ty);
    return *align;
  }
  const MsDef *def = body_def(body, ty);
  for (const Within *at = up; at != NULL; at = at->up) {
    if (at->def == def) {
      return 0;
    }
  }
  const Within here = {def, up};
  if (def->c_array_len > 0) {
    uint32_t elem_align = 1;
    const uint32_t elem_bytes = c_size(body, def->c_array_elem, &elem_align, &here);
    if (elem_bytes == 0) {
      return 0;
    }
    *align = elem_align;
    return elem_bytes * def->c_array_len;
  }
  const MsDecl *decl = def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
  const bool is_union = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union;
  const bool is_packed = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.packed;
  uint32_t size = 0;
  *align = 1;
  for (size_t index = 0; index < def->fields.len; index++) {
    uint32_t field_align = 1;
    const uint32_t bytes = c_size(body, def->fields.ptr[index].ty, &field_align, &here);
    if (bytes == 0) {
      return 0;
    }
    if (is_union) {
      size = bytes > size ? bytes : size;
      *align = field_align > *align ? field_align : *align;
    } else if (is_packed) {
      size += bytes;
    } else {
      size = (size + field_align - 1) / field_align * field_align + bytes;
      *align = field_align > *align ? field_align : *align;
    }
  }
  return is_packed ? size : (size + *align - 1) / *align * *align;
}

void body_check_c_struct_bytes(Body *body, MsPos pos, MsName fn_name, MsTy ty, const char *what, MsSpan param_name) {
  if (ty == MS_TY_NONE || !body_is_c_struct(body, ty)) {
    return;
  }
  uint32_t align = 1;
  const uint32_t bytes = c_size(body, ty, &align, NULL);
  if (bytes == 0 || bytes <= MAX_C_STRUCT_BYTES) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "extern fn %N %s", fn_name, what);
  if (param_name.len != 0) {
    ms_check_appendf(body->program, &text, " %S as", param_name);
  }
  ms_strbuild_append_text(&text, " C struct ");
  externs_type_name(body, &text, ty);
  ms_strbuild_printf(&text, " by value, but it is %u bytes; a C struct crosses by value only up to %u bytes, and a bigger "
                            "one goes through a Ptr[", bytes, MAX_C_STRUCT_BYTES);
  externs_type_name(body, &text, ty);
  ms_strbuild_append_byte(&text, ']');
  externs_report(body, pos, text);
}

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
  if (expr->u.list.len != len && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "fixed-size array %T expects %u elements, found %u", expected, len, expr->u.list.len);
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
    if (!body->quiet) {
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
      if (local != NULL && !local->is_var) {
        const MsSpan lname = ms_names_span(body->program->names, local->name);
        ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                         "cannot assign through immutable binding %S; declare it with 'var %S = ...'", lname, lname);
      } else if (local == NULL) {
        ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE,
                         "cannot assign to element of a non-mutable fixed-size array");
      }
    }
    if (call->u.call.args.len >= 2) {
      (void)body_expect(body, call->u.call.args.ptr[0].value, body_primitive(body, MS_BUILTIN_Int), (MsSpan){0});
      (void)body_expect(body, call->u.call.args.ptr[1].value, elem, (MsSpan){0});
    }
    *result = body_primitive(body, MS_BUILTIN_Void);
    return true;
  }
  if (call->u.call.args.len != 0 && !body->quiet) {
    ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE, "length() takes no arguments");
  }
  *result = body_primitive(body, MS_BUILTIN_Int);
  return true;
}

void body_check_c_struct(Body *body, const MsDecl *decl, const MsSymbol *symbol) {
  const MsDef *def = symbol != NULL && symbol->ty != MS_TY_NONE ? body_def(body, symbol->ty) : NULL;
  if (def == NULL || body->quiet) {
    return;
  }
  if (decl->u.type.is_union && def->fields.len == 0) {
    ms_check_reportf(body->program, body->module, decl->pos, MS_CHECK_TYPE,
                     "extern union %N must have at least one field", decl->u.type.name);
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
      ms_check_reportf(body->program, body->module, ast_field->pos, MS_CHECK_TYPE,
                       "field %N of C struct %N borrows its value, which C cannot hold; store the value by copy or through a Ptr",
                       def->fields.ptr[index].name, decl->u.type.name);
      continue;
    }
    if (externs_is_raw_ptr(types, checked_ty)) {
      ms_check_reportf(body->program, body->module, ast_field->pos, MS_CHECK_TYPE,
                       "field %N of C struct %N has non-null pointer type %T; zero-initialized C structs hold null, so write %T?",
                       def->fields.ptr[index].name, decl->u.type.name, checked_ty, checked_ty);
      continue;
    }
    if (body_is_c_struct(body, field) && c_struct_holds(body, field, def, NULL)) {
      ms_check_reportf(body->program, body->module, ast_field->pos, MS_CHECK_TYPE,
                       "C struct %N holds itself through field %N, so it would be infinitely large; hold the other struct through a Ptr",
                       decl->u.type.name, def->fields.ptr[index].name);
      continue;
    }
    if (externs_c_value(body, checked_ty) || body_is_c_struct(body, checked_ty)) {
      externs_check_nested_ptr(body, ast_field->pos, checked_ty);
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_check_appendf(body->program, &text, "field %N of C struct %N has type ",
                     def->fields.ptr[index].name, decl->u.type.name);
    externs_type_name(body, &text, checked_ty);
    ms_strbuild_append_text(&text, ", which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr "
                                   "and other C structs (extern types with fields)");
    externs_report(body, ast_field->pos, text);
  }
}
