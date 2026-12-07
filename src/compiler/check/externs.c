/* compiler/check/externs.c: the signature of a user `extern fn`, which crosses the native ABI.
 *
 * Parameters and results are sized numbers, Bool, String, Bytes, C pointers (`Ptr[T]` of @std/c.ms), `extern type`s
 * the program declares and Lists of them; a parameter may also be a function of those, and a result a Result whose error is a code/message
 * alternative. */
#include "compiler/check/body.h"
#include "compiler/check/call_internal.h"
#include "compiler/syntax/parse.h"

static const char *const CROSSES = "sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them";
static const size_t MAX_CALLBACK_PARAMS = 6;

/* An `extern type` declared outside the standard library. */
static bool user_extern(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, ty);
  return ms_ty_kind(types, ty) == MS_TY_NATIVE && ms_ty_arg_count(types, ty) == 0 && def != NULL &&
         ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module);
}

/* A non-null C pointer (`Ptr[T]` or `ConstPtr[T]`). */
static bool is_raw_ptr(const MsTyTable *types, MsTy ty) {
  return (ms_ty_is(types, ty, MS_BUILTIN_Ptr) || ms_ty_is(types, ty, MS_BUILTIN_ConstPtr)) &&
         ms_ty_arg_count(types, ty) == 1;
}

/* A nullable C pointer (`Ptr[T]?` or `ConstPtr[T]?`). */
static bool is_nullable_ptr(const MsTyTable *types, MsTy ty) {
  return ms_ty_is(types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, ty) == 1 &&
         is_raw_ptr(types, ms_ty_args(types, ty)[0]);
}

/* The pointee of `Ptr[T]`, `ConstPtr[T]`, `Ptr[T]?`, or `ConstPtr[T]?`, or MS_TY_NONE. */
static MsTy ptr_pointee(const MsTyTable *types, MsTy ty) {
  if (is_nullable_ptr(types, ty)) {
    ty = ms_ty_args(types, ty)[0];
  }
  return is_raw_ptr(types, ty) ? ms_ty_args(types, ty)[0] : MS_TY_NONE;
}

/* A value C holds in memory: a sized number, Int, Float, Bool or a C pointer (`Ptr`/`ConstPtr`, optional or not). */
static bool c_value(const Body *body, MsTy ty) {
  static const char *const SCALARS[] = {"Int",    "Int8",   "Int16", "Int32",   "Int64", "UInt8",
                                        "UInt16", "UInt32", "UInt64", "Float", "Float32", "Float64", "Bool"};
  const MsTyTable *types = &body->program->types;
  if (is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return true;
  }
  const MsSpan name = ms_names_span(body->program->names, ms_ty_row(types, ty)->id);
  for (size_t index = 0; index < MS_COUNT_OF(SCALARS); index++) {
    if (ms_span_is_text(name, SCALARS[index])) {
      return true;
    }
  }
  return false;
}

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

static bool crosses_element(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return c_value(body, ty) || ms_ty_is(types, ty, MS_BUILTIN_String) || ms_ty_is(types, ty, MS_BUILTIN_Bytes) ||
         user_extern(body, ty);
}

static bool crosses_native(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (body_is_c_struct(body, ty)) {
    return true; /* by value, as C passes a struct; a List of them is not a C type */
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

static void report(Body *body, MsPos pos, MsStrBuild text) {
  ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

static void type_name(Body *body, MsStrBuild *out, MsTy ty) {
  ms_strbuild_append(out, ms_names_span(body->program->names, ms_ty_row(&body->program->types, ty)->name));
}

/* Whether every case of the error alternative carries nothing, `code: Int`, `message: String`, or both. */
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
      const bool message = ms_span_is_text(name, "message") && ms_ty_is(types, fields->ptr[at].ty, MS_BUILTIN_String);
      if (!code && !message) {
        return false;
      }
    }
  }
  return true;
}

static void check_nested_ptr(Body *body, MsPos pos, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsTy inner = ptr_pointee(types, ty);
  if (inner != MS_TY_NONE && is_raw_ptr(types, inner)) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "nested C pointer ");
    ms_ty_show(&text, body->program->names, types, ty);
    ms_strbuild_append_text(&text, " must be nullable; write ");
    ms_ty_show(&text, body->program->names, types, inner);
    ms_strbuild_append_text(&text, "? inside the pointer");
    report(body, pos, text);
  }
}

/* Whether `ty` is `CErrno[T]` or `CLastError[T]` from `@std/c.ms`; writes `T` to `*inner_out`. */
static bool is_c_errno_wrapper(const Body *body, MsTy ty, MsTy *inner_out) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, ty);
  if (def == NULL || def->symbol == 0 || ms_ty_arg_count(types, ty) != 1) {
    return false;
  }
  const MsSymbol *sym = &body->program->symbols.ptr[def->symbol];
  if (!ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[sym->module].id), "@std/c.ms")) {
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

static void check_result(Body *body, const MsFunc *func, MsTy result) {
  const MsTyTable *types = &body->program->types;
  const MsPos pos = func->result->pos;
  MsTy errno_inner = MS_TY_NONE;
  if (is_c_errno_wrapper(body, result, &errno_inner)) {
    if (ms_ty_is(types, errno_inner, MS_BUILTIN_Void)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "extern result ");
      ms_ty_show(&text, body->program->names, types, result);
      ms_strbuild_append_text(&text, " cannot wrap Void; wrap the C return value type instead");
      report(body, pos, text);
      return;
    }
    if (is_raw_ptr(types, errno_inner)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "extern result has non-null pointer type ");
      ms_ty_show(&text, body->program->names, types, errno_inner);
      ms_strbuild_append_text(&text, "; C may return null, so write ");
      ms_ty_show(&text, body->program->names, types, errno_inner);
      ms_strbuild_append_byte(&text, '?');
      report(body, pos, text);
      return;
    }
    if (!c_value(body, errno_inner) && !body_is_c_struct(body, errno_inner)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "extern result ");
      ms_ty_show(&text, body->program->names, types, result);
      ms_strbuild_append_text(&text, " wraps non-C type ");
      ms_ty_show(&text, body->program->names, types, errno_inner);
      ms_strbuild_append_text(&text, "; CErrno and CLastError wrap sized numbers, Int, Float, Bool, nullable Ptr/ConstPtr, or C structs");
      report(body, pos, text);
      return;
    }
    check_nested_ptr(body, pos, errno_inner);
    return;
  }
  if (is_raw_ptr(types, result)) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "extern result has non-null pointer type ");
    ms_ty_show(&text, body->program->names, types, result);
    ms_strbuild_append_text(&text, "; C may return null, so write ");
    ms_ty_show(&text, body->program->names, types, result);
    ms_strbuild_append_byte(&text, '?');
    report(body, pos, text);
    return;
  }
  if (ms_ty_is(types, result, MS_BUILTIN_Result) && ms_ty_arg_count(types, result) == 2) {
    const MsTy ok = ms_ty_args(types, result)[0];
    const MsTy error = ms_ty_args(types, result)[1];
    MsStrBuild text = ms_strbuild_new();
    if (!ms_ty_is(types, ok, MS_BUILTIN_Void) && (!crosses_native(body, ok) || body_is_c_struct(body, ok))) {
      ms_strbuild_append_text(&text, "extern Result value has type ");
      type_name(body, &text, ok);
      ms_strbuild_printf(&text, ", which cannot cross the native boundary; an extern Result holds %s, or Void", CROSSES);
      report(body, pos, text);
    } else if (!reportable_error(body, error)) {
      ms_strbuild_append_text(&text, "extern error type ");
      type_name(body, &text, error);
      ms_strbuild_append_text(&text, " must be an alternative whose cases carry nothing, `code Int`, `message String`, or "
                                     "both; the native returns the status 1 + the case index and fills code_out and "
                                     "message_out");
      report(body, pos, text);
    } else {
      ms_strbuild_free(&text);
    }
  } else if (!ms_ty_is(types, result, MS_BUILTIN_Void) && !crosses_native(body, result)) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "extern result has type ");
    type_name(body, &text, result);
    ms_strbuild_printf(&text, ", which cannot cross the native boundary; an extern returns %s, Void, or a Result of one",
                       CROSSES);
    report(body, pos, text);
  } else {
    check_nested_ptr(body, pos, result);
  }
}

/* What C itself can take or return: a C value, a C struct, an opaque C type, or (as a result) Void. */
static bool c_type(const Body *body, MsTy ty) {
  return c_value(body, ty) || body_is_c_struct(body, ty) || user_extern(body, ty) ||
         ms_ty_is(&body->program->types, ty, MS_BUILTIN_Void);
}

static void report_not_c(Body *body, MsPos pos, const MsFunc *func, MsTy ty, const char *what, MsSpan name) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "extern fn ");
  ms_strbuild_append(&text, ms_names_span(body->program->names, func->name));
  ms_strbuild_printf(&text, " passes a C struct by value, so it is a C function, and its %s", what);
  if (name.len != 0) {
    ms_strbuild_append_byte(&text, ' ');
    ms_strbuild_append(&text, name);
  }
  ms_strbuild_append_text(&text, " has type ");
  type_name(body, &text, ty);
  ms_strbuild_append_text(&text, ", which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C "
                                 "structs (extern types with fields)");
  report(body, pos, text);
}

/* The largest C struct that crosses by value. Up to 16 bytes every supported C ABI passes a struct in registers or by
 * the address of a copy; a bigger one needs conventions (arm64's x8 result pointer, stack copies) that the back ends
 * would have to grow, so it goes through a Ptr. */
static const uint32_t MAX_C_STRUCT_BYTES = 16;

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

/* The C structs a search has passed through, innermost first. */
typedef struct Within {
  const MsDef *def;
  const struct Within *up;
} Within;

/* The C size of C value or C struct `ty` (`align` receives its alignment): each field at its natural alignment in
 * declaration order (or packed / union layout). Returns 0 when cyclic or holding a non-C field. */
static uint32_t c_size(const Body *body, MsTy ty, uint32_t *align, const Within *up) {
  if (!body_is_c_struct(body, ty)) {
    if (!c_value(body, ty)) {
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

/* Reports C struct `ty` passed or returned by value (`what`: "passes parameter", named `name`, or "returns") when it
 * is over 16 bytes. */
static void check_c_struct_bytes(Body *body, MsPos pos, const MsFunc *func, MsTy ty, const char *what, MsSpan name) {
  if (ty == MS_TY_NONE || !body_is_c_struct(body, ty)) {
    return;
  }
  uint32_t align = 1;
  const uint32_t bytes = c_size(body, ty, &align, NULL);
  if (bytes == 0 || bytes <= MAX_C_STRUCT_BYTES) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "extern fn ");
  ms_strbuild_append(&text, ms_names_span(body->program->names, func->name));
  ms_strbuild_printf(&text, " %s", what);
  if (name.len != 0) {
    ms_strbuild_append_byte(&text, ' ');
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, " as");
  }
  ms_strbuild_append_text(&text, " C struct ");
  type_name(body, &text, ty);
  ms_strbuild_printf(&text, " by value, but it is %u bytes; a C struct crosses by value only up to %u bytes, and a bigger "
                            "one goes through a Ptr[", bytes, MAX_C_STRUCT_BYTES);
  type_name(body, &text, ty);
  ms_strbuild_append_byte(&text, ']');
  report(body, pos, text);
}

/* An extern that passes a C struct is a C function: every parameter and its result are C types. */
static void check_c_function(Body *body, const MsFunc *func, MsTy fn_ty) {
  const MsTyTable *types = &body->program->types;
  const size_t count = ms_ty_param_count(types, fn_ty);
  const MsTy raw_result = ms_ty_row(types, fn_ty)->result;
  MsTy result = raw_result;
  MsTy errno_inner = MS_TY_NONE;
  if (raw_result != MS_TY_NONE && is_c_errno_wrapper(body, raw_result, &errno_inner)) {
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
    check_c_struct_bytes(body, func->params.ptr[index]->pos, func, ty, "passes parameter",
                         ms_names_span(body->program->names, func->params.ptr[index]->name));
    if (ty != MS_TY_NONE && !c_type(body, ty)) {
      report_not_c(body, func->params.ptr[index]->pos, func, ty, "parameter",
                   ms_names_span(body->program->names, func->params.ptr[index]->name));
    }
  }
  if (func->result != NULL) {
    check_c_struct_bytes(body, func->result->pos, func, result, "returns", (MsSpan){0});
  }
  if (func->result != NULL && result != MS_TY_NONE && !c_type(body, result)) {
    report_not_c(body, func->result->pos, func, result, "result", (MsSpan){0});
  }
}

void body_check_extern(Body *body, const MsDecl *decl, MsTy fn_ty) {
  const MsFunc *func = &decl->u.fn;
  const MsTyTable *types = &body->program->types;
  if (!ms_check_is_user_module(body->program, body->module) || body->quiet) {
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, func->name);
  const MsSpan sym_name = func->link_name.len != 0 ? func->link_name : name;
  if (ms_span_starts_with_text(sym_name, "msrt_") || ms_span_starts_with_text(sym_name, "msstd_")) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "extern fn ");
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, " names a runtime-internal symbol; msrt_ and msstd_ natives are reserved for bundled "
                                   "standard modules, so call the standard library instead");
    report(body, decl->pos, text);
  }
  if (func->type_params.len != 0) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "an extern fn cannot be generic; declare the concrete types the native symbol takes");
    report(body, decl->pos, text);
  }
  const size_t count = ms_ty_param_count(types, fn_ty);
  for (uint32_t index = 0; index < func->params.len && index < count; index++) {
    const MsParam *param = func->params.ptr[index];
    const MsTy ty = ms_ty_params(types, fn_ty)[index].ty;
    MsStrBuild text = ms_strbuild_new();
    const MsSpan param_name = ms_names_span(body->program->names, param->name);
    if (param->is_mutable) {
      ms_strbuild_append_text(&text, "extern parameter ");
      ms_strbuild_append(&text, param_name);
      ms_strbuild_append_text(&text, " cannot be var; a native borrows its arguments");
      report(body, param->pos, text);
    } else if (param->def != NULL && !ms_ty_is(types, ty, MS_BUILTIN_Nullable)) { /* a nullable's own default is implicit: its type is what fails */
      ms_strbuild_append_text(&text, "extern parameter ");
      ms_strbuild_append(&text, param_name);
      ms_strbuild_append_text(&text, " cannot have a default; the native symbol takes every argument");
      report(body, param->pos, text);
    } else if (ty != MS_TY_NONE && ms_ty_kind(types, ty) == MS_TY_FUNCTION) {
      if (!crosses_callback(body, ty)) {
        ms_strbuild_append_text(&text, "extern parameter ");
        ms_strbuild_append(&text, param_name);
        ms_strbuild_append_text(&text, " has type ");
        ms_ty_show(&text, body->program->names, types, ty);
        ms_strbuild_printf(&text, ", which cannot cross the native boundary; a function an extern takes has at most %zu "
                                  "parameters of sized numbers, Bool, String, Bytes or extern types this program "
                                  "declares, and returns a number, Bool, String, Bytes or Void",
                           MAX_CALLBACK_PARAMS);
        report(body, param->pos, text);
      } else {
        ms_strbuild_free(&text);
      }
    } else if (ty != MS_TY_NONE && !holds_invalid(types, ty, 6) && !crosses_native(body, ty)) {
      ms_strbuild_append_text(&text, "extern parameter ");
      ms_strbuild_append(&text, param_name);
      ms_strbuild_append_text(&text, " has type ");
      type_name(body, &text, ty);
      ms_strbuild_append_text(&text, ", which cannot cross the native boundary; an extern takes sized numbers, Bool, "
                                     "String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of "
                                     "them");
      report(body, param->pos, text);
    } else {
      ms_strbuild_free(&text);
      if (ty != MS_TY_NONE) {
        check_nested_ptr(body, param->pos, ty);
      }
    }
  }
  const MsTy result = ms_ty_row(types, fn_ty)->result;
  if (func->result != NULL && result != MS_TY_NONE && !holds_invalid(types, result, 6)) {
    check_result(body, func, result);
  }
  check_c_function(body, func, fn_ty);
}

static bool c_pointee_ok(const Body *body, MsTy element) {
  const MsTyTable *types = &body->program->types;
  return (c_value(body, element) && !is_raw_ptr(types, element)) || body_is_c_struct(body, element);
}

void body_check_ptr_access(Body *body, const MsExpr *callee, MsTy receiver) {
  const MsTyTable *types = &body->program->types;
  if (!is_raw_ptr(types, receiver)) {
    return;
  }
  const MsSpan operation = ms_names_span(body->program->names, callee->u.member.name);
  const MsTy element = ms_ty_args(types, receiver)[0];
  const bool in_c_std =
      ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[body->module].id), "@std/c.ms");
  if ((!ms_span_is_text(operation, "read") && !ms_span_is_text(operation, "write") && !ms_span_is_text(operation, "at")) ||
      c_pointee_ok(body, element) || (in_c_std && ms_ty_kind(types, element) == MS_TY_VARIABLE)) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, ms_ty_is(types, receiver, MS_BUILTIN_ConstPtr) ? "ConstPtr." : "Ptr.");
  ms_strbuild_append(&text, operation);
  ms_strbuild_append_text(&text, " needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable "
                                 "Ptr/ConstPtr, or C struct), but ");
  ms_ty_show(&text, body->program->names, types, receiver);
  ms_strbuild_append_text(&text, " points at ");
  ms_ty_show(&text, body->program->names, types, element);
  report(body, callee->pos, text);
}

static const MsSymbol *symbol_for_decl(const Body *body, MsNodeRef decl) {
  const MsCheckProgram *program = body->program;
  for (size_t i = 0; i < program->symbols.len; i++) {
    const MsSymbol *sym = &program->symbols.ptr[i];
    if (sym->module == decl.module && sym->decl != NULL && sym->decl->id == decl.node) {
      return sym;
    }
  }
  return NULL;
}

static bool is_ptr_chain_method(const Body *body, const MsExpr *callee) {
  if (callee->kind == MS_E_APPLY) {
    callee = callee->u.apply.left;
  }
  if (callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsSpan name = ms_names_span(body->program->names, callee->u.member.name);
  return ms_span_is_text(name, "at") || ms_span_is_text(name, "cast") || ms_span_is_text(name, "as_const");
}

const MsExpr *body_c_ptr_arg_root(const Body *body, MsRef ref, const MsExpr *expr) {
  if (ref.kind != MS_REF_NATIVE) {
    return NULL;
  }
  const MsSymbol *sym = symbol_for_decl(body, ref.decl);
  if (sym == NULL || sym->kind != MS_SYMBOL_FN || sym->decl == NULL || sym->decl->kind != MS_D_FN ||
      !sym->decl->u.fn.external) {
    return NULL;
  }
  const MsExpr *cur = expr;
  while (cur != NULL && cur->kind == MS_E_CALL && is_ptr_chain_method(body, cur->u.call.callee)) {
    const MsExpr *mc = cur->u.call.callee;
    if (mc->kind == MS_E_APPLY) {
      mc = mc->u.apply.left;
    }
    cur = mc->u.member.left;
  }
  return cur != NULL && cur->kind == MS_E_CALL ? cur : NULL;
}

static bool is_c_cast_target(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return c_pointee_ok(body, ty) || user_extern(body, ty) || ms_ty_is(types, ty, MS_BUILTIN_Void);
}

static bool is_c_module_type(const Body *body, MsTy ty, const char *name) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE) {
    return false;
  }
  const MsSymbol *sym = &body->program->symbols.ptr[def->symbol];
  return ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[sym->module].id), "@std/c.ms") &&
         ms_span_is_text(ms_names_span(body->program->names, sym->name), name);
}

/* A type C promotes variadic arguments to: 32- and 64-bit integers, Float64, or a C pointer. */
static bool c_variadic_type(const Body *body, MsTy ty) {
  static const char *const ALLOWED[] = {"Int", "Int32", "Int64", "UInt32", "UInt64", "Float", "Float64"};
  const MsTyTable *types = &body->program->types;
  if (is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return true;
  }
  const MsSpan name = ms_names_span(body->program->names, ms_ty_row(types, ty)->id);
  for (size_t index = 0; index < MS_COUNT_OF(ALLOWED); index++) {
    if (ms_span_is_text(name, ALLOWED[index])) {
      return true;
    }
  }
  return false;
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
    if (arg->has_name) {
      ty = MS_TY_NONE; /* the call reports the label: a variadic argument has no parameter to name */
    } else {
      const MsExpr *c_ptr_before = body->c_ptr_arg;
      body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value);
      /* a literal has C's own type: `int` for an integer, `double` for a fraction */
      ty = body_expr(body, arg->value, body_c_literal_type(body, arg->value));
      body->c_ptr_arg = c_ptr_before;
      if ((ty == MS_TY_NONE || ms_ty_is_invalid(types, ty)) && body->program->diagnostics.len == diagnostics_before) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "this variadic argument has no C type; give it one with a typed local, e.g. "
                                       "`x CInt := 1`, and pass that");
        report(body, arg->value->pos, text);
      }
      if (ty != MS_TY_NONE && !ms_ty_is_invalid(types, ty) && !c_variadic_type(body, ty)) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "variadic argument has type ");
        ms_ty_show(&text, body->program->names, types, ty);
        ms_strbuild_append_text(&text, ", which C does not pass through `...`; use Int32, UInt32, Int64, UInt64, "
                                       "Float64, or a Ptr/ConstPtr (C promotes narrower numbers, so widen first)");
        report(body, arg->value->pos, text);
      }
    }
    const MsName none = ms_names_intern(body->program->names, ms_span_of_text("_"));
    ms_ty_param_list_push(&params, (MsTyParam){.name = none, .ty = ty, .flags = MS_PARAM_POSITIONAL});
  }
  if (written <= fixed) {
    ms_ty_param_list_free(&params);
    return;
  }
  const MsName fn = ms_names_intern(body->program->names, ms_span_of_text("fn"));
  const MsTyDesc desc = {.name = fn, .id = fn, .kind = MS_TY_FUNCTION, .params = params.ptr,
                         .param_count = (uint32_t)params.len, .result = ms_ty_result(types, target->sig),
                         .result_ref = false};
  target->sig = ms_ty_intern(types, &desc);
  ms_ty_param_list_free(&params);
}

/* `c_fn(f)`: C calls `f` through a bare address, so `f` is a top-level function (a closure has captures C has no
 * place to keep) whose parameters and result are values C can pass. */
static void check_c_fn_target(Body *body, const MsExpr *expr, const MsTy *arg_tys, size_t arg_count) {
  const MsTyTable *types = &body->program->types;
  if (arg_count < 1 || expr->u.call.args.len < 1 || arg_tys[0] == MS_TY_NONE || holds_invalid(types, arg_tys[0], 4)) {
    return;
  }
  const MsExpr *value = expr->u.call.args.ptr[0].value;
  const MsSymbol *symbol = value->kind == MS_E_NAME && body_find_local(body, value->u.sym) == NULL
                               ? body_find_symbol(body, value->u.sym)
                               : NULL;
  if (symbol == NULL || symbol->decl == NULL || symbol->decl->kind != MS_D_FN ||
      ms_ty_kind(types, arg_tys[0]) != MS_TY_FUNCTION) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "`c_fn` needs a top-level function; C has no place to keep a closure's captures, so pass "
                                   "state through a `Ptr[Void]` argument");
    report(body, expr->pos, text);
    return;
  }
  const MsTyParam *params = ms_ty_params(types, arg_tys[0]);
  for (size_t index = 0; index < ms_ty_param_count(types, arg_tys[0]); index++) {
    if (!holds_invalid(types, params[index].ty, 4) && !c_value(body, params[index].ty)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "`c_fn` parameter type ");
      ms_ty_show(&text, body->program->names, types, params[index].ty);
      ms_strbuild_append_text(&text, " is not a C value (a number, `Bool`, `Ptr`, or `ConstPtr`)");
      report(body, expr->pos, text);
    }
  }
  const MsTy result = ms_ty_result(types, arg_tys[0]);
  if (result != MS_TY_NONE && !holds_invalid(types, result, 4) && !ms_ty_is(types, result, MS_BUILTIN_Void) &&
      !c_value(body, result)) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "`c_fn` result type ");
    ms_ty_show(&text, body->program->names, types, result);
    ms_strbuild_append_text(&text, " is not a C value (a number, `Bool`, `Ptr`, `ConstPtr`, or `Void`)");
    report(body, expr->pos, text);
  }
}

void body_check_c_call(Body *body, const MsExpr *expr, MsRef ref, MsTy result, const MsTy *arg_tys, size_t arg_count,
                       const MsTy *type_args, size_t type_arg_count) {
  if (body->quiet || !body_reports(body) ||
      (ref.kind != MS_REF_NATIVE && ref.kind != MS_REF_FUNCTION && ref.kind != MS_REF_TYPE)) {
    return;
  }
  const MsTyTable *types = &body->program->types;
  if (ref.kind == MS_REF_TYPE) {
    const MsDef *def = body_def(body, result);
    const MsDecl *decl = def != NULL && def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) {
      if (expr->u.call.args.len > 1) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "extern union ");
        ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
        ms_strbuild_append_text(&text, " constructor takes at most one field; pass 0 arguments or one named field");
        report(body, expr->pos, text);
      } else if (expr->u.call.args.len == 1 && !expr->u.call.args.ptr[0].has_name) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "extern union ");
        ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
        ms_strbuild_append_text(&text, " constructor requires a named field, e.g. ");
        ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
        ms_strbuild_append_text(&text, "(field: value)");
        report(body, expr->u.call.args.ptr[0].value->pos, text);
      }
    }
    return;
  }
  if (ref.owner != MS_TY_NONE && is_raw_ptr(types, ref.owner) && is_raw_ptr(types, result)) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_APPLY) {
      callee = callee->u.apply.left;
    }
    if (callee->kind == MS_E_MEMBER &&
        ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "cast")) {
      const MsTy target_ty = ms_ty_args(types, result)[0];
      if (!holds_invalid(types, target_ty, 4) && ms_ty_kind(types, target_ty) != MS_TY_VARIABLE &&
          !is_c_cast_target(body, target_ty)) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "pointer cast target ");
        ms_ty_show(&text, body->program->names, types, target_ty);
        ms_strbuild_append_text(&text, " is not a C type (expected a C value, C struct, opaque extern type, or Void)");
        report(body, expr->pos, text);
      }
    }
    return;
  }
  if (ref.owner != MS_TY_NONE &&
      (is_c_module_type(body, ref.owner, "CStr") || is_c_module_type(body, ref.owner, "CWStr") ||
       is_c_module_type(body, ref.owner, "CMemory"))) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_MEMBER &&
        ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "pointer")) {
      if (expr != body->c_ptr_arg) {
        MsStrBuild text = ms_strbuild_new();
        ms_strbuild_append_text(&text, "`.pointer()` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps");
        report(body, expr->pos, text);
      }
    }
    return;
  }
  const MsSymbol *sym = symbol_for_decl(body, ref.decl);
  if (sym == NULL ||
      !ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[sym->module].id), "@std/c.ms")) {
    return;
  }
  const MsSpan name = ms_names_span(body->program->names, sym->name);
  if (ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align") || ms_span_is_text(name, "c_memory")) {
    if (type_arg_count >= 1 && type_args[0] != MS_TY_NONE && !holds_invalid(types, type_args[0], 4) &&
        ms_ty_kind(types, type_args[0]) != MS_TY_VARIABLE && !c_pointee_ok(body, type_args[0])) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "`");
      ms_strbuild_append(&text, name);
      ms_strbuild_append_text(&text, "` needs a C value or C struct, not ");
      ms_ty_show(&text, body->program->names, types, type_args[0]);
      report(body, expr->pos, text);
    }
    return;
  }
  if (ms_span_is_text(name, "c_fn")) {
    check_c_fn_target(body, expr, arg_tys, arg_count);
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
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "`");
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, "` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps");
    report(body, expr->pos, text);
  }
  if (is_ptr_to && arg_count >= 1 && arg_tys[0] != MS_TY_NONE && !holds_invalid(types, arg_tys[0], 4) &&
      !c_pointee_ok(body, arg_tys[0])) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "`");
    ms_strbuild_append(&text, name);
    ms_strbuild_append_text(&text, "` needs a C value or C struct, not ");
    ms_ty_show(&text, body->program->names, types, arg_tys[0]);
    report(body, expr->pos, text);
  }
  if (is_list && arg_count >= 1 && ms_ty_is(types, arg_tys[0], MS_BUILTIN_List) &&
      ms_ty_arg_count(types, arg_tys[0]) == 1) {
    const MsTy elem = ms_ty_args(types, arg_tys[0])[0];
    if (!holds_invalid(types, elem, 4) && (!c_value(body, elem) || is_raw_ptr(types, elem))) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "`list_ptr` needs a List of C values (sized number, Int, Float, Bool, or nullable Ptr/ConstPtr), not ");
      ms_ty_show(&text, body->program->names, types, elem);
      report(body, expr->pos, text);
    }
  }
}

void body_report_c_value(Body *body, MsPos pos, MsSpan name) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "`");
  ms_strbuild_append(&text, name);
  ms_strbuild_append_text(&text, "` is an operation of @std/c.ms that compiles to machine instructions, not a function "
                                 "value; call it, or call it inside a closure");
  report(body, pos, text);
}

bool body_is_c_function(const Body *body, const MsSymbol *symbol) {
  const MsCheckProgram *program = body->program;
  return symbol->kind == MS_SYMBOL_FN && symbol->decl != NULL && symbol->decl->kind == MS_D_FN &&
         symbol->decl->u.fn.bodiless &&
         ms_span_is_text(ms_names_span(program->names, program->modules.ptr[symbol->module].id), "@std/c.ms");
}

void body_check_c_construct(Body *body, MsPos pos, MsTy ty) {
  const MsDef *def = body_def(body, ty);
  const bool c_pointer = is_raw_ptr(&body->program->types, ty) ||
                         (def != NULL && ms_ty_kind(&body->program->types, ty) == MS_TY_NATIVE &&
                          ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module));
  if (!c_pointer || body->quiet || !body_reports(body)) {
    return;
  }
  MsStrBuild text = ms_strbuild_new();
  type_name(body, &text, ty);
  ms_strbuild_append_text(&text, " is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?");
  report(body, pos, text);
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
  if (expr->u.list.len != len && body_reports(body) && !body->quiet) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_printf(&text, "fixed-size array ");
    ms_ty_show(&text, body->program->names, &body->program->types, expected);
    ms_strbuild_printf(&text, " expects %u elements, found %u", len, expr->u.list.len);
    report(body, expr->pos, text);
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
    report(body, call->pos, text);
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
    report(body, decl->pos, text);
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
      report(body, ast_field->pos, text);
      continue;
    }
    if (is_raw_ptr(types, checked_ty)) {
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
      report(body, ast_field->pos, text);
      continue;
    }
    if (body_is_c_struct(body, field) && c_struct_holds(body, field, def, NULL)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "C struct ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
      ms_strbuild_append_text(&text, " holds itself through field ");
      ms_strbuild_append(&text, ms_names_span(body->program->names, def->fields.ptr[index].name));
      ms_strbuild_append_text(&text, ", so it would be infinitely large; hold the other struct through a Ptr");
      report(body, ast_field->pos, text);
      continue;
    }
    if (c_value(body, checked_ty) || body_is_c_struct(body, checked_ty)) {
      check_nested_ptr(body, ast_field->pos, checked_ty);
      continue;
    }
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, "field ");
    ms_strbuild_append(&text, ms_names_span(body->program->names, def->fields.ptr[index].name));
    ms_strbuild_append_text(&text, " of C struct ");
    ms_strbuild_append(&text, ms_names_span(body->program->names, decl->u.type.name));
    ms_strbuild_append_text(&text, " has type ");
    type_name(body, &text, checked_ty);
    ms_strbuild_append_text(&text, ", which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr "
                                   "and other C structs (extern types with fields)");
    report(body, ast_field->pos, text);
  }
}
