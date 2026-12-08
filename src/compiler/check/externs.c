/* compiler/check/externs.c: checking user `extern fn`s, C structs/unions/arrays, pointers, and `@std/c.ms` calls. */
#include "compiler/check/body.h"
#include "compiler/natives/native_sigs.h"
#include "compiler/syntax/parse.h"

static const char *const CROSSES = "sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them";
static const size_t MAX_CALLBACK_PARAMS = 6;
static const uint32_t MAX_C_STRUCT_BYTES = 16;

typedef struct Within {
  const MsDef *def;
  const struct Within *up;
} Within;

static bool is_std_c_module(const Body *body, uint32_t module) {
  return ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[module].id), "@std/c.ms");
}

static bool user_extern(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, ty);
  return ms_ty_kind(types, ty) == MS_TY_NATIVE && ms_ty_arg_count(types, ty) == 0 && def != NULL &&
         ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module);
}

static bool opaque_extern(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, ty);
  return ms_ty_kind(types, ty) == MS_TY_NATIVE && ms_ty_arg_count(types, ty) == 0 && def != NULL && def->symbol != 0;
}

static bool is_nullable_ptr(const MsTyTable *types, MsTy ty) {
  const MsTy inner = ms_ty_unwrap_nullable(types, ty);
  return inner != MS_TY_NONE && body_is_raw_ptr(types, inner);
}

static MsTy ptr_pointee(const MsTyTable *types, MsTy ty) {
  const MsTy inner = ms_ty_unwrap_nullable(types, ty);
  if (inner != MS_TY_NONE && body_is_raw_ptr(types, inner)) {
    ty = inner;
  }
  return body_is_raw_ptr(types, ty) ? ms_ty_args(types, ty)[0] : MS_TY_NONE;
}

static bool c_scalar_value(const MsTyTable *types, MsTy ty) {
  const MsBuiltin b = ms_ty_builtin(types, ty);
  return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_Bool;
}

static uint32_t c_scalar_bytes(const MsTyTable *types, MsTy ty) {
  const MsBuiltin b = ms_ty_builtin(types, ty);
  if (b == MS_BUILTIN_Bool || b == MS_BUILTIN_Int8 || b == MS_BUILTIN_UInt8) {
    return 1;
  }
  if (b == MS_BUILTIN_Int16 || b == MS_BUILTIN_UInt16) {
    return 2;
  }
  if (b == MS_BUILTIN_Int32 || b == MS_BUILTIN_UInt32 || b == MS_BUILTIN_Float32) {
    return 4;
  }
  return 8;
}

static bool c_ptr_target_ok(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE) {
    return false;
  }
  if (ms_ty_is_invalid(types, ty) || ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    return true;
  }
  if (body_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return c_ptr_target_ok(body, ptr_pointee(types, ty));
  }
  return c_scalar_value(types, ty) || body_is_c_struct(body, ty) || opaque_extern(body, ty) ||
         ms_ty_is(types, ty, MS_BUILTIN_Void);
}

static bool has_nested_nonnull_ptr(const MsTyTable *types, MsTy ty) {
  const MsTy inner = ptr_pointee(types, ty);
  return inner != MS_TY_NONE && (body_is_raw_ptr(types, inner) || has_nested_nonnull_ptr(types, inner));
}

static bool c_value(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (body_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return c_ptr_target_ok(body, ptr_pointee(types, ty));
  }
  return ms_ty_is(types, ty, MS_BUILTIN_CFn) || c_scalar_value(types, ty);
}

static bool crosses_element(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return c_value(body, ty) || ms_ty_is(types, ty, MS_BUILTIN_String) || ms_ty_is(types, ty, MS_BUILTIN_Bytes) ||
         user_extern(body, ty);
}

static bool crosses_native(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (body_is_c_struct(body, ty)) {
    return true;
  }
  if (ms_ty_is(types, ty, MS_BUILTIN_List) && ms_ty_arg_count(types, ty) == 1) {
    return crosses_element(body, ms_ty_args(types, ty)[0]);
  }
  return crosses_element(body, ty);
}

static bool crosses_callback(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsTy result = ms_ty_row(types, ty)->result;
  const bool result_ok = result == MS_TY_NONE || ms_ty_is(types, result, MS_BUILTIN_Void) ||
                         (crosses_element(body, result) && !user_extern(body, result));
  if (ms_ty_param_count(types, ty) > MAX_CALLBACK_PARAMS || !result_ok) {
    return false;
  }
  for (size_t index = 0; index < ms_ty_param_count(types, ty); index++) {
    if (!crosses_element(body, ms_ty_params(types, ty)[index].ty)) {
      return false;
    }
  }
  return true;
}

static void externs_report(Body *body, MsPos pos, MsStrBuild text) {
  ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void append_c_type_name(Body *body, MsStrBuild *out, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (body_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    ms_ty_show(out, body->program->names, types, ty);
    return;
  }
  ms_strbuild_append(out, ms_names_span(body->program->names, ms_ty_row(types, ty)->name));
}

static void check_nested_ptr(Body *body, MsPos pos, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  for (MsTy cur = ty;;) {
    const MsTy inner = ptr_pointee(types, cur);
    if (inner == MS_TY_NONE) {
      return;
    }
    if (body_is_raw_ptr(types, inner)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "nested C pointer %T must be nullable; write %T? inside the pointer", ty, inner);
      return;
    }
    cur = inner;
  }
}

static bool reportable_error(Body *body, MsTy error) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, error);
  if (def == NULL || ms_ty_kind(types, error) != MS_TY_ALTERNATIVE || def->cases.len == 0) {
    return false;
  }
  for (size_t index = 0; index < def->cases.len; index++) {
    const MsTyParamList *fields = &def->cases.ptr[index].fields;
    for (size_t at = 0; at < fields->len; at++) {
      const MsSpan name = ms_names_span(body->program->names, fields->ptr[at].name);
      const bool code = ms_span_is_text(name, "code") && ms_ty_is(types, fields->ptr[at].ty, MS_BUILTIN_Int);
      const bool msg = ms_span_is_text(name, "message") && ms_ty_is(types, fields->ptr[at].ty, MS_BUILTIN_String);
      if (!code && !msg) {
        return false;
      }
    }
  }
  return true;
}

static bool is_c_module_wrapper(const Body *body, MsTy ty, MsTy *inner_out) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, ty);
  if (def == NULL || def->symbol == 0 || ms_ty_arg_count(types, ty) != 1) {
    return false;
  }
  const MsSymbol *sym = &body->program->symbols.ptr[def->symbol];
  if (!is_std_c_module(body, sym->module)) {
    return false;
  }
  const MsSpan name = ms_names_span(body->program->names, sym->name);
  if (!ms_span_is_text(name, "CErrno") && !ms_span_is_text(name, "CLastError")) {
    return false;
  }
  if (inner_out != NULL) {
    *inner_out = ms_ty_args(types, ty)[0];
  }
  return true;
}

/* ---- C structs, unions and fixed-size arrays ---- */

bool body_is_c_struct(const Body *body, MsTy ty) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE) {
    return false;
  }
  return def->c_array_len > 0 || (def->symbol != 0 && ms_check_decl_is_c_struct(body->program->symbols.ptr[def->symbol].decl));
}

static uint32_t c_size(const Body *body, MsTy ty, uint32_t *align, const Within *up) {
  const MsTyTable *types = &body->program->types;
  if (!body_is_c_struct(body, ty)) {
    if (!c_value(body, ty)) {
      return 0;
    }
    *align = c_scalar_bytes(types, ty);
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
    uint32_t fa = 1;
    const uint32_t bytes = c_size(body, def->fields.ptr[index].ty, &fa, &here);
    if (bytes == 0) {
      return 0;
    }
    if (is_union) {
      size = bytes > size ? bytes : size;
      *align = fa > *align ? fa : *align;
    } else if (is_packed) {
      size += bytes;
    } else {
      size = (size + fa - 1) / fa * fa + bytes;
      *align = fa > *align ? fa : *align;
    }
  }
  return is_packed ? size : (size + *align - 1) / *align * *align;
}

static void check_c_struct_bytes(Body *body, MsPos pos, MsName fn_name, MsTy ty, const char *what, MsSpan param_name) {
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
  append_c_type_name(body, &text, ty);
  ms_strbuild_printf(&text, " by value, but it is %u bytes; a C struct crosses by value only up to %u bytes, and a bigger "
                            "one goes through a Ptr[", bytes, MAX_C_STRUCT_BYTES);
  append_c_type_name(body, &text, ty);
  ms_strbuild_append_byte(&text, ']');
  externs_report(body, pos, text);
}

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

/* The binding a C array element set changes: the root of `place`, or NULL when `place` lies in C memory behind a
 * `Ptr` or `ConstPtr`, which changes no binding (a write through a `ConstPtr` is reported at `pos`). */
static const MsExpr *array_set_root(Body *body, const MsExpr *place, MsPos pos) {
  MsExpr *container = NULL, *key = NULL;
  while (ms_expr_index(place, &container, &key)) {
    place = container;
  }
  const bool saved_quiet = body->quiet;
  while (place->kind == MS_E_MEMBER) {
    body->quiet = true;
    const MsTy left = body_expr(body, place->u.member.left, MS_TY_NONE);
    body->quiet = saved_quiet;
    if (ms_ty_is(&body->program->types, left, MS_BUILTIN_ConstPtr)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory");
    }
    if (body_is_raw_ptr(&body->program->types, left)) {
      return NULL;
    }
    place = place->u.member.left;
    while (ms_expr_index(place, &container, &key)) {
      place = container;
    }
  }
  return place;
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
  if (!is_set) {
    if (call->u.call.args.len != 0 && !body->quiet) {
      ms_check_reportf(body->program, body->module, call->pos, MS_CHECK_TYPE, "length() takes no arguments");
    }
    *result = body_primitive(body, MS_BUILTIN_Int);
    return true;
  }
  if (!body->quiet) {
    const MsExpr *root = array_set_root(body, callee->u.member.left, call->pos);
    const MsLocal *local = root != NULL && root->kind == MS_E_NAME ? body_find_local(body, root->u.sym) : NULL;
    if (root == NULL) {
      /* C memory behind a pointer: no binding changes */
    } else if (local != NULL && !local->is_var) {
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
    } else if (body_is_raw_ptr(types, checked_ty)) {
      ms_check_reportf(body->program, body->module, ast_field->pos, MS_CHECK_TYPE,
                       "field %N of C struct %N has non-null pointer type %T; zero-initialized C structs hold null, so write %T?",
                       def->fields.ptr[index].name, decl->u.type.name, checked_ty, checked_ty);
    } else if (body_is_c_struct(body, field) && c_struct_holds(body, field, def, NULL)) {
      ms_check_reportf(body->program, body->module, ast_field->pos, MS_CHECK_TYPE,
                       "C struct %N holds itself through field %N, so it would be infinitely large; hold the other struct through a Ptr",
                       decl->u.type.name, def->fields.ptr[index].name);
    } else if (c_value(body, checked_ty) || body_is_c_struct(body, checked_ty)) {
      check_nested_ptr(body, ast_field->pos, checked_ty);
    } else {
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(body->program, &text, "field %N of C struct %N has type ",
                       def->fields.ptr[index].name, decl->u.type.name);
      append_c_type_name(body, &text, checked_ty);
      ms_strbuild_append_text(&text, ", which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr "
                                     "and other C structs (extern types with fields)");
      externs_report(body, ast_field->pos, text);
    }
  }
}

/* ---- extern function checking & ms-sig verification ---- */

static void check_result(Body *body, const MsFunc *func, MsTy result) {
  const MsTyTable *types = &body->program->types;
  const MsPos pos = func->result->pos;
  MsTy errno_inner = MS_TY_NONE;
  if (is_c_module_wrapper(body, result, &errno_inner)) {
    if (ms_ty_is(types, errno_inner, MS_BUILTIN_Void)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "extern result %T cannot wrap Void; wrap the C return value type instead", result);
    } else if (body_is_raw_ptr(types, errno_inner)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "extern result has non-null pointer type %T; C may return null, so write %T?",
                       errno_inner, errno_inner);
    } else if (!c_value(body, errno_inner) && !body_is_c_struct(body, errno_inner)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "extern result %T wraps non-C type %T; CErrno and CLastError wrap sized numbers, Int, Float, Bool, nullable Ptr/ConstPtr, or C structs",
                       result, errno_inner);
    } else {
      check_nested_ptr(body, pos, errno_inner);
    }
    return;
  }
  if (body_is_raw_ptr(types, result)) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                     "extern result has non-null pointer type %T; C may return null, so write %T?", result, result);
    return;
  }
  MsTy error = MS_TY_NONE;
  const MsTy ok = ms_ty_unwrap_result(types, result, &error);
  if (ok != MS_TY_NONE) {
    MsStrBuild text = ms_strbuild_new();
    if (!ms_ty_is(types, ok, MS_BUILTIN_Void) && (!crosses_native(body, ok) || body_is_c_struct(body, ok))) {
      ms_strbuild_append_text(&text, "extern Result value has type ");
      append_c_type_name(body, &text, ok);
      ms_strbuild_printf(&text, ", which cannot cross the native boundary; an extern Result holds %s, or Void", CROSSES);
      externs_report(body, pos, text);
    } else if (!reportable_error(body, error)) {
      ms_strbuild_append_text(&text, "extern error type ");
      append_c_type_name(body, &text, error);
      ms_strbuild_append_text(&text, " must be an alternative whose cases carry nothing, `code Int`, `message String`, or "
                                     "both; the native returns the status 1 + the case index and fills code_out and "
                                     "message_out");
      externs_report(body, pos, text);
    } else {
      ms_strbuild_free(&text);
    }
  } else if (!ms_ty_is(types, result, MS_BUILTIN_Void) && !crosses_native(body, result)) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "extern result has type ");
    append_c_type_name(body, &text, result);
    ms_strbuild_printf(&text, ", which cannot cross the native boundary; an extern returns %s, Void, or a Result of one",
                       CROSSES);
    externs_report(body, pos, text);
  } else {
    check_nested_ptr(body, pos, result);
  }
}

static void report_not_c(Body *body, MsPos pos, const MsFunc *func, MsTy ty, const char *what, MsSpan name) {
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "extern fn %N passes a C struct by value, so it is a C function, and its %s",
                   func->name, what);
  if (name.len != 0) {
    ms_check_appendf(body->program, &text, " %S", name);
  }
  ms_strbuild_append_text(&text, " has type ");
  append_c_type_name(body, &text, ty);
  ms_strbuild_append_text(&text, ", which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C "
                                 "structs (extern types with fields)");
  externs_report(body, pos, text);
}

static bool c_type(const Body *body, MsTy ty) {
  return c_value(body, ty) || body_is_c_struct(body, ty) || user_extern(body, ty) ||
         ms_ty_is(&body->program->types, ty, MS_BUILTIN_Void);
}

static void check_c_function(Body *body, const MsFunc *func, MsTy fn_ty) {
  const MsTyTable *types = &body->program->types;
  const size_t count = ms_ty_param_count(types, fn_ty);
  const MsTy raw_result = ms_ty_row(types, fn_ty)->result;
  MsTy result = raw_result;
  MsTy errno_inner = MS_TY_NONE;
  if (raw_result != MS_TY_NONE && is_c_module_wrapper(body, raw_result, &errno_inner)) {
    result = errno_inner;
  }
  bool any = result != MS_TY_NONE && body_is_c_struct(body, result);
  for (size_t index = 0; index < count && !any; index++) {
    any = body_is_c_struct(body, ms_ty_params(types, fn_ty)[index].ty);
  }
  if (!any) {
    return;
  }
  for (uint32_t index = 0; index < func->params.len && index < count; index++) {
    const MsTy ty = ms_ty_params(types, fn_ty)[index].ty;
    const MsSpan pname = ms_names_span(body->program->names, func->params.ptr[index]->name);
    check_c_struct_bytes(body, func->params.ptr[index]->pos, func->name, ty, "passes parameter", pname);
    if (ty != MS_TY_NONE && !c_type(body, ty)) {
      report_not_c(body, func->params.ptr[index]->pos, func, ty, "parameter", pname);
    }
  }
  if (func->result != NULL) {
    check_c_struct_bytes(body, func->result->pos, func->name, result, "returns", (MsSpan){0});
    if (result != MS_TY_NONE && !c_type(body, result)) {
      report_not_c(body, func->result->pos, func, result, "result", (MsSpan){0});
    }
  }
}

enum { MAX_CLASSES = 2 * NS_MAX_PARAMS };

static size_t declared_classes(const MsTyTable *types, MsTy ty, char *out, size_t used) {
  const MsTy inner = ms_ty_unwrap_nullable(types, ty);
  if (inner != MS_TY_NONE) {
    if (ms_ty_kind(types, inner) == MS_TY_FUNCTION) {
      out[used++] = 'A';
      return used;
    }
    out[used++] = 'H';
    return declared_classes(types, inner, out, used);
  }
  char cls = 'A';
  if (ms_ty_is(types, ty, MS_BUILTIN_String)) {
    cls = 'S';
  } else if (ms_ty_is(types, ty, MS_BUILTIN_Bytes) || ms_ty_is(types, ty, MS_BUILTIN_List)) {
    cls = 'V';
  } else if (ms_ty_is(types, ty, MS_BUILTIN_Map) || ms_ty_is(types, ty, MS_BUILTIN_Set)) {
    cls = 'M';
  } else if (ms_ty_kind(types, ty) == MS_TY_TYPE && ms_ty_builtin(types, ty) == MS_BUILTIN_NONE) {
    cls = 'R';
  }
  out[used++] = cls;
  return used;
}

static char sig_class(uint8_t kind) {
  if (kind == NS_STR_IN || kind == NS_STR_MUT) {
    return 'S';
  }
  if (kind == NS_VEC_IN || kind == NS_VEC_MUT) {
    return 'V';
  }
  if (kind == NS_MAP_IN || kind == NS_MAP_MUT) {
    return 'M';
  }
  if (kind == NS_HAS_RAW) {
    return 'H';
  }
  if (kind == NS_VALUE || kind == NS_ADDR_IN || kind == NS_ADDR_MUT || kind == NS_OUT_SCALAR || kind == NS_VALUE_DESC) {
    return 'A';
  }
  return 0;
}

static bool prefix_matches(const char *declared, size_t wanted, size_t from, const char *sig, size_t count, size_t at,
                           size_t *furthest) {
  if (from > *furthest) {
    *furthest = from;
  }
  if (from == wanted) {
    return true;
  }
  if (declared[from] != 'R') {
    return at < count && sig[at] == declared[from] && prefix_matches(declared, wanted, from + 1, sig, count, at + 1, furthest);
  }
  for (size_t take = 1; at + take <= count && (sig[at + take - 1] == 'H' || sig[at + take - 1] == 'A'); take++) {
    if (prefix_matches(declared, wanted, from + 1, sig, count, at + take, furthest)) {
      return true;
    }
  }
  return false;
}

static void externs_check_native_sig(Body *body, const MsDecl *decl, MsTy fn_ty) {
  const MsTyTable *types = &body->program->types;
  const MsSpan name = ms_names_span(body->program->names, decl->u.fn.name);
  const MsNativeSig *sig = ms_native_sig_find(name);
  if (sig == NULL) {
    return;
  }
  char declared[MAX_CLASSES];
  size_t wanted = 0;
  for (size_t index = 0; index < ms_ty_param_count(types, fn_ty); index++) {
    if (wanted + 2 > MAX_CLASSES) {
      ms_check_reportf(body->program, body->module, decl->pos, MS_CHECK_TYPE,
                       "extern fn %S declares more parameters than a native can take", name);
      return;
    }
    wanted = declared_classes(types, ms_ty_params(types, fn_ty)[index].ty, declared, wanted);
  }
  char classes[NS_MAX_PARAMS];
  size_t count = 0;
  for (size_t at = 0; at < sig->count; at++) {
    const char c = sig_class(sig->kinds[at]);
    if (c != 0) {
      classes[count++] = c;
    }
  }
  size_t furthest = 0;
  if (prefix_matches(declared, wanted, 0, classes, count, 0, &furthest)) {
    return;
  }
  const char have[2] = {furthest < wanted ? declared[furthest] : '-', 0};
  ms_check_reportf(body->program, body->module, decl->pos, MS_CHECK_TYPE,
                   "extern fn %S does not match its ms-sig: operand %zu of the declaration is class %s (S string, V list or bytes, M map or set, H presence flag, R record, A other value); change the declaration or the `ms-sig:` comment so both name the same parameters",
                   name, furthest + 1, have);
}

void body_check_extern(Body *body, const MsDecl *decl, MsTy fn_ty) {
  const MsFunc *func = &decl->u.fn;
  const MsTyTable *types = &body->program->types;
  if (body->quiet) {
    return;
  }
  if (!ms_check_is_user_module(body->program, body->module)) {
    externs_check_native_sig(body, decl, fn_ty);
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, func->name);
  if (ms_span_starts_with_text(name, "msrt_") || ms_span_starts_with_text(name, "msstd_")) {
    ms_check_reportf(body->program, body->module, decl->pos, MS_CHECK_TYPE,
                     "extern fn %S names a runtime-internal symbol; msrt_ and msstd_ natives are reserved for bundled standard modules, so call the standard library instead",
                     name);
  }
  if (func->type_params.len != 0) {
    ms_check_reportf(body->program, body->module, decl->pos, MS_CHECK_TYPE,
                     "an extern fn cannot be generic; declare the concrete types the native symbol takes");
  }
  const size_t count = ms_ty_param_count(types, fn_ty);
  for (uint32_t index = 0; index < func->params.len && index < count; index++) {
    const MsParam *param = func->params.ptr[index];
    const MsTy ty = ms_ty_params(types, fn_ty)[index].ty;
    const MsSpan pname = ms_names_span(body->program->names, param->name);
    if (param->is_mutable) {
      ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                       "extern parameter %S cannot be var; a native borrows its arguments", pname);
    } else if ((param->moving && (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION)) || param->holding) {
      ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                       "extern parameter %S cannot be %s; a native borrows its arguments", pname,
                       param->moving ? "move" : "hold");
    } else if (param->def != NULL && !param->implied_default) {
      ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                       "extern parameter %S cannot have a default; the native symbol takes every argument", pname);
    } else if (ty != MS_TY_NONE && ms_ty_kind(types, ty) == MS_TY_FUNCTION) {
      if (!crosses_callback(body, ty)) {
        ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                         "extern parameter %S has type %T, which cannot cross the native boundary; a function an extern takes has at most %zu parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void",
                         pname, ty, MAX_CALLBACK_PARAMS);
      }
    } else if (ty != MS_TY_NONE && !ms_ty_has_invalid(types, ty) && !crosses_native(body, ty)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "extern parameter ");
      ms_strbuild_append(&text, pname);
      ms_strbuild_append_text(&text, " has type ");
      append_c_type_name(body, &text, ty);
      ms_strbuild_append_text(&text, ", which cannot cross the native boundary; an extern takes sized numbers, Bool, "
                                     "String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them");
      externs_report(body, param->pos, text);
    } else if (ty != MS_TY_NONE) {
      check_nested_ptr(body, param->pos, ty);
    }
  }
  const MsTy result = ms_ty_row(types, fn_ty)->result;
  if (func->result != NULL && result != MS_TY_NONE && !ms_ty_has_invalid(types, result)) {
    check_result(body, func, result);
  }
  check_c_function(body, func, fn_ty);
}

/* ---- C pointers, variadic C calls & @std/c.ms checks ---- */

static bool c_pointee_ok(const Body *body, MsTy element) {
  const MsTyTable *types = &body->program->types;
  return (c_value(body, element) && !body_is_raw_ptr(types, element) && !has_nested_nonnull_ptr(types, element)) ||
         body_is_c_struct(body, element);
}

void body_check_ptr_access(Body *body, const MsExpr *callee, MsTy receiver) {
  const MsTyTable *types = &body->program->types;
  if (!body_is_raw_ptr(types, receiver)) {
    return;
  }
  const MsSpan operation = ms_names_span(body->program->names, callee->u.member.name);
  const MsTy element = ms_ty_args(types, receiver)[0];
  const bool moves_value =
      ms_span_is_text(operation, "read") || ms_span_is_text(operation, "write") || ms_span_is_text(operation, "copy");
  if (!moves_value || c_pointee_ok(body, element) ||
      (is_std_c_module(body, body->module) && ms_ty_kind(types, element) == MS_TY_VARIABLE)) {
    return;
  }
  ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_TYPE,
                   "%s.%S needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but %T points at %T",
                   ms_ty_is(types, receiver, MS_BUILTIN_ConstPtr) ? "ConstPtr" : "Ptr", operation, receiver, element);
}

static const MsSymbol *symbol_for_decl(const Body *body, MsNodeRef decl) {
  const MsSymbolId id = ms_check_decl_symbol(body->program, decl.module, decl.node);
  return id != 0 ? &body->program->symbols.ptr[id] : NULL;
}

bool body_is_c_call(const Body *body, MsRef ref, bool c_fn) {
  if (c_fn) {
    return true;
  }
  if (ref.kind != MS_REF_NATIVE) {
    return false;
  }
  const MsSymbol *sym = symbol_for_decl(body, ref.decl);
  return sym != NULL && sym->kind == MS_SYMBOL_FN && sym->decl != NULL && sym->decl->kind == MS_D_FN &&
         sym->decl->u.fn.external;
}

const MsExpr *body_c_ptr_arg_root(const Body *body, MsRef ref, const MsExpr *expr, bool c_fn) {
  if (!body_is_c_call(body, ref, c_fn)) {
    return NULL;
  }
  const MsExpr *cur = expr;
  while (cur != NULL && cur->kind == MS_E_CALL) {
    const MsExpr *mc = cur->u.call.callee;
    if (mc->kind == MS_E_APPLY) {
      mc = mc->u.apply.left;
    }
    if (mc->kind != MS_E_MEMBER ||
        !ms_span_is_text(ms_names_span(body->program->names, mc->u.member.name), "as_const")) {
      break;
    }
    cur = mc->u.member.left;
  }
  return cur != NULL && cur->kind == MS_E_CALL ? cur : NULL;
}

static bool is_c_module_type(const Body *body, MsTy ty, const char *name) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE) {
    return false;
  }
  const MsSymbol *sym = &body->program->symbols.ptr[def->symbol];
  return is_std_c_module(body, sym->module) && ms_span_is_text(ms_names_span(body->program->names, sym->name), name);
}

bool body_is_c_memory(const Body *body, MsTy ty) {
  return is_c_module_type(body, ty, "CMemory");
}

static bool c_variadic_type(const MsTyTable *types, MsTy ty) {
  if (body_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return true;
  }
  const MsBuiltin b = ms_ty_builtin(types, ty);
  return b == MS_BUILTIN_Int || b == MS_BUILTIN_Int32 || b == MS_BUILTIN_Int64 || b == MS_BUILTIN_UInt32 ||
         b == MS_BUILTIN_UInt64 || b == MS_BUILTIN_Float || b == MS_BUILTIN_Float64;
}

void body_extend_variadic(Body *body, const MsExpr *call, Target *target) {
  if (target->ref.kind != MS_REF_NATIVE) {
    return;
  }
  const MsSymbol *sym = symbol_for_decl(body, target->ref.decl);
  if (sym == NULL || sym->kind != MS_SYMBOL_FN || sym->decl == NULL || sym->decl->kind != MS_D_FN ||
      !sym->decl->u.fn.external || !sym->decl->u.fn.variadic) {
    return;
  }
  MsTyTable *types = &body->program->types;
  const size_t fixed = ms_ty_param_count(types, target->sig);
  const uint32_t written = call->u.call.args.len;
  MsTyParamList params = {0};
  for (size_t at = 0; at < fixed; at++) {
    ms_ty_param_list_push(&params, ms_ty_params(types, target->sig)[at]);
  }
  for (uint32_t at = (uint32_t)fixed; at < written; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at];
    MsTy ty = MS_TY_NONE;
    const size_t diagnostics_before = body->program->diagnostics.len;
    if (!arg->has_name) {
      const MsExpr *c_ptr_before = body->c_ptr_arg;
      body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value, target->c_fn);
      ty = body_expr(body, arg->value, body_c_literal_type(body, arg->value));
      body->c_ptr_arg = c_ptr_before;
      if ((ty == MS_TY_NONE || ms_ty_is_invalid(types, ty)) && body->program->diagnostics.len == diagnostics_before) {
        ms_check_reportf(body->program, body->module, arg->value->pos, MS_CHECK_TYPE,
                         "this variadic argument has no C type; give it one with a typed local, e.g. `x CInt := 1`, and pass that");
      }
      if (ty != MS_TY_NONE && !ms_ty_is_invalid(types, ty) && !c_variadic_type(types, ty)) {
        ms_check_reportf(body->program, body->module, arg->value->pos, MS_CHECK_TYPE,
                         "variadic argument has type %T, which C does not pass through `...`; use Int32, UInt32, Int64, UInt64, Float64, or a Ptr/ConstPtr (C promotes narrower numbers, so widen first)",
                         ty);
      }
    }
    const MsName none = ms_names_intern(body->program->names, ms_span_of_text("_"));
    ms_ty_param_list_push(&params, (MsTyParam){.name = none, .ty = ty, .flags = MS_PARAM_POSITIONAL});
  }
  if (written > fixed) {
    target->sig = ms_ty_function(types, body->program->names, params.ptr, (uint32_t)params.len,
                                 ms_ty_result(types, target->sig), false);
  }
  ms_ty_param_list_free(&params);
}

void body_check_c_signature(Body *body, MsPos pos, const char *name, MsTy fn_ty) {
  const MsTyTable *types = &body->program->types;
  const MsTyParam *params = ms_ty_params(types, fn_ty);
  for (size_t index = 0; index < ms_ty_param_count(types, fn_ty); index++) {
    if (!ms_ty_has_invalid(types, params[index].ty) && !c_value(body, params[index].ty)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "`%s` parameter type %T is not a C value (a number, `Bool`, `Ptr`, or `ConstPtr`)",
                       name, params[index].ty);
    }
  }
  const MsTy result = ms_ty_result(types, fn_ty);
  if (result != MS_TY_NONE && !ms_ty_has_invalid(types, result) && !ms_ty_is(types, result, MS_BUILTIN_Void) &&
      !c_value(body, result)) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                     "`%s` result type %T is not a C value (a number, `Bool`, `Ptr`, `ConstPtr`, or `Void`)",
                     name, result);
  }
}

void body_check_c_call(Body *body, const MsExpr *expr, MsRef ref, MsTy result, const MsTy *arg_tys, size_t arg_count,
                       const MsTy *type_args, size_t type_arg_count) {
  if (body->quiet || (ref.kind != MS_REF_NATIVE && ref.kind != MS_REF_FUNCTION && ref.kind != MS_REF_TYPE)) {
    return;
  }
  const MsTyTable *types = &body->program->types;
  if (ref.kind == MS_REF_TYPE) {
    const MsDef *def = body_def(body, result);
    const MsDecl *decl = def != NULL && def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) {
      if (expr->u.call.args.len > 1) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "extern union %N constructor takes at most one field; pass 0 arguments or one named field",
                         decl->u.type.name);
      } else if (expr->u.call.args.len == 1 && !expr->u.call.args.ptr[0].has_name) {
        ms_check_reportf(body->program, body->module, expr->u.call.args.ptr[0].value->pos, MS_CHECK_TYPE,
                         "extern union %N constructor requires a named field, e.g. %N(field: value)",
                         decl->u.type.name, decl->u.type.name);
      }
    }
    return;
  }
  if (ref.owner != MS_TY_NONE && body_is_raw_ptr(types, ref.owner) && body_is_raw_ptr(types, result)) {
    return;
  }
  if (ref.owner != MS_TY_NONE &&
      (is_c_module_type(body, ref.owner, "CStr") || is_c_module_type(body, ref.owner, "CWStr") ||
       is_c_module_type(body, ref.owner, "CMemory"))) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_MEMBER &&
        ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "pointer") &&
        expr != body->c_ptr_arg) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "`.pointer()` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps");
    }
    return;
  }
  const MsSymbol *sym = symbol_for_decl(body, ref.decl);
  if (sym == NULL || !is_std_c_module(body, sym->module)) {
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, sym->name);
  if (ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align") || ms_span_is_text(name, "c_memory")) {
    if (type_arg_count >= 1 && type_args[0] != MS_TY_NONE && !ms_ty_has_invalid(types, type_args[0]) &&
        ms_ty_kind(types, type_args[0]) != MS_TY_VARIABLE && !c_pointee_ok(body, type_args[0])) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "`%S` needs a C value or C struct, not %T", name, type_args[0]);
    }
    return;
  }
  if (ms_span_is_text(name, "c_fn")) {
    if (arg_count >= 1 && expr->u.call.args.len >= 1 && arg_tys[0] != MS_TY_NONE &&
        !ms_ty_has_invalid(types, arg_tys[0])) {
      const MsExpr *value = expr->u.call.args.ptr[0].value;
      const MsSymbol *fn_sym = value->kind == MS_E_NAME && body_find_local(body, value->u.sym) == NULL
                                   ? body_find_symbol(body, value->u.sym)
                                   : NULL;
      if (fn_sym == NULL || fn_sym->decl == NULL || fn_sym->decl->kind != MS_D_FN ||
          ms_ty_kind(types, arg_tys[0]) != MS_TY_FUNCTION) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "`c_fn` needs a top-level function; C has no place to keep a closure's captures, so pass state through a `Ptr[Void]` argument");
      } else {
        body_check_c_signature(body, expr->pos, "c_fn", arg_tys[0]);
      }
    }
    return;
  }
  if (!body_is_c_function(body, sym)) {
    return;
  }
  const bool is_ptr_to = ms_span_is_text(name, "pointer_to") || ms_span_is_text(name, "const_pointer_to");
  const bool is_bytes = ms_span_is_text(name, "bytes_ptr");
  const bool is_list = ms_span_is_text(name, "list_ptr");
  if (!is_ptr_to && !is_bytes && !is_list) {
    return;
  }
  if (expr != body->c_ptr_arg) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "`%S` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps",
                     name);
  }
  if (is_ptr_to && arg_count >= 1 && arg_tys[0] != MS_TY_NONE && !ms_ty_has_invalid(types, arg_tys[0]) &&
      !c_pointee_ok(body, arg_tys[0])) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "`%S` needs a C value or C struct, not %T", name, arg_tys[0]);
  }
  if (is_list && arg_count >= 1 && ms_ty_is(types, arg_tys[0], MS_BUILTIN_List) &&
      ms_ty_arg_count(types, arg_tys[0]) == 1) {
    const MsTy elem = ms_ty_args(types, arg_tys[0])[0];
    if (!ms_ty_has_invalid(types, elem) &&
        (!c_value(body, elem) || body_is_raw_ptr(types, elem) || has_nested_nonnull_ptr(types, elem))) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "`list_ptr` needs a List of C values (sized number, Int, Float, Bool, or nullable Ptr/ConstPtr), not %T",
                       elem);
    }
  }
}

void body_report_c_value(Body *body, MsPos pos, MsSpan name) {
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                   "`%S` is an operation of @std/c.ms that compiles to machine instructions, not a function value; "
                   "call it, or call it inside a closure",
                   name);
}

bool body_is_c_function(const Body *body, const MsSymbol *symbol) {
  return symbol->kind == MS_SYMBOL_FN && symbol->decl != NULL && symbol->decl->kind == MS_D_FN &&
         symbol->decl->u.fn.bodiless && is_std_c_module(body, symbol->module);
}

void body_check_c_construct(Body *body, MsPos pos, MsTy ty) {
  const MsDef *def = body_def(body, ty);
  const bool c_pointer = body_is_raw_ptr(&body->program->types, ty) ||
                         (def != NULL && ms_ty_kind(&body->program->types, ty) == MS_TY_NATIVE &&
                          ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module));
  if (c_pointer && !body->quiet) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                     "%S is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?",
                     ms_names_span(body->program->names, ms_ty_row(&body->program->types, ty)->name));
  }
}
