/* compiler/check/externs.c: the signature of a user `extern fn`, which crosses the native ABI.
 *
 * Parameters and results are sized numbers, Bool, String, Bytes, C pointers (`Ptr[T]` of @std/c.ms), `extern type`s
 * the program declares and Lists of them; a parameter may also be a function of those, and a result a Result whose error is a code/message
 * alternative. */
#include "compiler/check/body.h"
#include "compiler/natives/native_sigs.h"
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

/* An opaque `extern type`, from the standard library or a user module: a valid C pointee. */
static bool opaque_extern(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  const MsDef *def = body_def(body, ty);
  return ms_ty_kind(types, ty) == MS_TY_NATIVE && ms_ty_arg_count(types, ty) == 0 && def != NULL && def->symbol != 0;
}

/* A non-null C pointer (`Ptr[T]` or `ConstPtr[T]`). */
bool externs_is_raw_ptr(const MsTyTable *types, MsTy ty) {
  return (ms_ty_is(types, ty, MS_BUILTIN_Ptr) || ms_ty_is(types, ty, MS_BUILTIN_ConstPtr)) &&
         ms_ty_arg_count(types, ty) == 1;
}

/* A nullable C pointer (`Ptr[T]?` or `ConstPtr[T]?`). */
static bool is_nullable_ptr(const MsTyTable *types, MsTy ty) {
  return ms_ty_is(types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, ty) == 1 &&
         externs_is_raw_ptr(types, ms_ty_args(types, ty)[0]);
}

/* The pointee of `Ptr[T]`, `ConstPtr[T]`, `Ptr[T]?`, or `ConstPtr[T]?`, or MS_TY_NONE. */
static MsTy ptr_pointee(const MsTyTable *types, MsTy ty) {
  if (is_nullable_ptr(types, ty)) {
    ty = ms_ty_args(types, ty)[0];
  }
  return externs_is_raw_ptr(types, ty) ? ms_ty_args(types, ty)[0] : MS_TY_NONE;
}

/* A scalar C value (sized number, Int, Float, Bool). */
static bool c_scalar_value(const Body *body, MsTy ty) {
  static const char *const SCALARS[] = {"Int",    "Int8",   "Int16", "Int32",   "Int64", "UInt8",
                                        "UInt16", "UInt32", "UInt64", "Float", "Float32", "Float64", "Bool"};
  const MsTyTable *types = &body->program->types;
  const MsSpan name = ms_names_span(body->program->names, ms_ty_row(types, ty)->id);
  for (size_t index = 0; index < MS_COUNT_OF(SCALARS); index++) {
    if (ms_span_is_text(name, SCALARS[index])) {
      return true;
    }
  }
  return false;
}

/* Whether `ty` is a valid pointee behind `Ptr[T]` / `ConstPtr[T]`: a C scalar, a C struct, an extern type, Void, or
 * another C pointer. The pointer chain ends at a finite type, so the walk needs no depth cap. */
static bool c_ptr_target_ok(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE) {
    return false;
  }
  if (ms_ty_is_invalid(types, ty) || ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    return true;
  }
  if (externs_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return c_ptr_target_ok(body, ptr_pointee(types, ty));
  }
  return c_scalar_value(body, ty) || body_is_c_struct(body, ty) || opaque_extern(body, ty) ||
         ms_ty_is(types, ty, MS_BUILTIN_Void);
}

/* Whether a C pointer holds a non-null `Ptr[U]` / `ConstPtr[U]` at any depth below its first level. */
static bool has_nested_nonnull_ptr(const MsTyTable *types, MsTy ty) {
  const MsTy inner = ptr_pointee(types, ty);
  if (inner == MS_TY_NONE) {
    return false;
  }
  return externs_is_raw_ptr(types, inner) || has_nested_nonnull_ptr(types, inner);
}

/* A value C holds in memory: a sized number, Int, Float, Bool, a callback, or a C pointer (`Ptr`/`ConstPtr`, optional
 * or not) at a valid C type. */
bool externs_c_value(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (externs_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    return c_ptr_target_ok(body, ptr_pointee(types, ty));
  }
  return ms_ty_is(types, ty, MS_BUILTIN_CFn) || c_scalar_value(body, ty);
}

static bool crosses_element(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  return externs_c_value(body, ty) || ms_ty_is(types, ty, MS_BUILTIN_String) || ms_ty_is(types, ty, MS_BUILTIN_Bytes) ||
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

void externs_report(Body *body, MsPos pos, MsStrBuild text) {
  ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

void externs_type_name(Body *body, MsStrBuild *out, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (externs_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
    ms_ty_show(out, body->program->names, types, ty);
    return;
  }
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

void externs_check_nested_ptr(Body *body, MsPos pos, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  for (MsTy cur = ty;;) {
    const MsTy inner = ptr_pointee(types, cur);
    if (inner == MS_TY_NONE) {
      return;
    }
    if (externs_is_raw_ptr(types, inner)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "nested C pointer %T must be nullable; write %T? inside the pointer", ty, inner);
      return;
    }
    cur = inner;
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
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "extern result %T cannot wrap Void; wrap the C return value type instead", result);
      return;
    }
    if (externs_is_raw_ptr(types, errno_inner)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "extern result has non-null pointer type %T; C may return null, so write %T?",
                       errno_inner, errno_inner);
      return;
    }
    if (!externs_c_value(body, errno_inner) && !body_is_c_struct(body, errno_inner)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "extern result %T wraps non-C type %T; CErrno and CLastError wrap sized numbers, Int, Float, Bool, nullable Ptr/ConstPtr, or C structs",
                       result, errno_inner);
      return;
    }
    externs_check_nested_ptr(body, pos, errno_inner);
    return;
  }
  if (externs_is_raw_ptr(types, result)) {
    ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                     "extern result has non-null pointer type %T; C may return null, so write %T?",
                     result, result);
    return;
  }
  if (ms_ty_is(types, result, MS_BUILTIN_Result) && ms_ty_arg_count(types, result) == 2) {
    const MsTy ok = ms_ty_args(types, result)[0];
    const MsTy error = ms_ty_args(types, result)[1];
    MsStrBuild text = ms_strbuild_new();
    if (!ms_ty_is(types, ok, MS_BUILTIN_Void) && (!crosses_native(body, ok) || body_is_c_struct(body, ok))) {
      ms_strbuild_append_text(&text, "extern Result value has type ");
      externs_type_name(body, &text, ok);
      ms_strbuild_printf(&text, ", which cannot cross the native boundary; an extern Result holds %s, or Void", CROSSES);
      externs_report(body, pos, text);
    } else if (!reportable_error(body, error)) {
      ms_strbuild_append_text(&text, "extern error type ");
      externs_type_name(body, &text, error);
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
    externs_type_name(body, &text, result);
    ms_strbuild_printf(&text, ", which cannot cross the native boundary; an extern returns %s, Void, or a Result of one",
                       CROSSES);
    externs_report(body, pos, text);
  } else {
    externs_check_nested_ptr(body, pos, result);
  }
}

/* What C itself can take or return: a C value, a C struct, an opaque C type, or (as a result) Void. */
static bool c_type(const Body *body, MsTy ty) {
  return externs_c_value(body, ty) || body_is_c_struct(body, ty) || user_extern(body, ty) ||
         ms_ty_is(&body->program->types, ty, MS_BUILTIN_Void);
}

static void report_not_c(Body *body, MsPos pos, const MsFunc *func, MsTy ty, const char *what, MsSpan name) {
  MsStrBuild text = ms_strbuild_new();
  ms_check_appendf(body->program, &text, "extern fn %N passes a C struct by value, so it is a C function, and its %s",
                   func->name, what);
  if (name.len != 0) {
    ms_check_appendf(body->program, &text, " %S", name);
  }
  ms_strbuild_append_text(&text, " has type ");
  externs_type_name(body, &text, ty);
  ms_strbuild_append_text(&text, ", which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C "
                                 "structs (extern types with fields)");
  externs_report(body, pos, text);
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
    body_check_c_struct_bytes(body, func->params.ptr[index]->pos, func->name, ty, "passes parameter",
                              ms_names_span(body->program->names, func->params.ptr[index]->name));
    if (ty != MS_TY_NONE && !c_type(body, ty)) {
      report_not_c(body, func->params.ptr[index]->pos, func, ty, "parameter",
                   ms_names_span(body->program->names, func->params.ptr[index]->name));
    }
  }
  if (func->result != NULL) {
    body_check_c_struct_bytes(body, func->result->pos, func->name, result, "returns", (MsSpan){0});
  }
  if (func->result != NULL && result != MS_TY_NONE && !c_type(body, result)) {
    report_not_c(body, func->result->pos, func, result, "result", (MsSpan){0});
  }
}

/* A native takes at most NS_MAX_PARAMS C parameters, and a declared parameter is at most two of them (flag + payload). */
enum { MAX_CLASSES = 2 * NS_MAX_PARAMS };

/* Appends the classes of one declared parameter type: `R` record, `S` string, `V` list/bytes, `M` map/set, `H` flag, `A` any. */
static size_t declared_classes(const MsTyTable *types, MsTy ty, char *out, size_t used) {
  if (ms_ty_is(types, ty, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, ty) == 1) {
    if (ms_ty_kind(types, ms_ty_args(types, ty)[0]) == MS_TY_FUNCTION) {
      out[used++] = 'A'; /* an optional closure is one pointer, null for none */
      return used;
    }
    out[used++] = 'H';
    return declared_classes(types, ms_ty_args(types, ty)[0], out, used);
  }
  char class = 'A';
  if (ms_ty_is(types, ty, MS_BUILTIN_String)) {
    class = 'S';
  } else if (ms_ty_is(types, ty, MS_BUILTIN_Bytes) || ms_ty_is(types, ty, MS_BUILTIN_List)) {
    class = 'V';
  } else if (ms_ty_is(types, ty, MS_BUILTIN_Map) || ms_ty_is(types, ty, MS_BUILTIN_Set)) {
    class = 'M';
  } else if (ms_ty_kind(types, ty) == MS_TY_TYPE && ms_ty_builtin(types, ty) == MS_BUILTIN_NONE) {
    class = 'R'; /* a record: the runtime takes its fields as separate parameters */
  }
  out[used++] = class;
  return used;
}

/* The class of one C parameter kind, or 0 for the kinds that are the runtime's own and name no source operand. */
static char sig_class(uint8_t kind) {
  switch (kind) {
  case NS_STR_IN:
  case NS_STR_MUT:
    return 'S';
  case NS_VEC_IN:
  case NS_VEC_MUT:
    return 'V';
  case NS_MAP_IN:
  case NS_MAP_MUT:
    return 'M';
  case NS_HAS_RAW:
    return 'H';
  case NS_VALUE:
  case NS_ADDR_IN:
  case NS_ADDR_MUT:
  case NS_OUT_SCALAR:
  case NS_VALUE_DESC:
    return 'A';
  default:
    return 0;
  }
}

/* Whether `declared[from..)` is a prefix of `sig[at..)`. A record takes one or more of the flags and values that follow. */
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
  const MsFunc *func = &decl->u.fn;
  const MsTyTable *types = &body->program->types;
  const MsSpan name = ms_names_span(body->program->names, func->name);
  const MsNativeSig *sig = ms_native_sig_find(name);
  if (sig == NULL) {
    return;
  }
  char declared[MAX_CLASSES];
  size_t wanted = 0;
  const size_t params = ms_ty_param_count(types, fn_ty);
  for (size_t index = 0; index < params; index++) {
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
    if (sig_class(sig->kinds[at]) != 0) {
      classes[count++] = sig_class(sig->kinds[at]);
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
    const MsSpan param_name = ms_names_span(body->program->names, param->name);
    if (param->is_mutable) {
      ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                       "extern parameter %S cannot be var; a native borrows its arguments", param_name);
    } else if ((param->moving && (ty == MS_TY_NONE || ms_ty_kind(types, ty) != MS_TY_FUNCTION)) || param->holding) {
      ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                       "extern parameter %S cannot be %s; a native borrows its arguments", param_name,
                       param->moving ? "move" : "hold");
    } else if (param->def != NULL && !param->implied_default) {
      ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                       "extern parameter %S cannot have a default; the native symbol takes every argument", param_name);
    } else if (ty != MS_TY_NONE && ms_ty_kind(types, ty) == MS_TY_FUNCTION) {
      if (!crosses_callback(body, ty)) {
        ms_check_reportf(body->program, body->module, param->pos, MS_CHECK_TYPE,
                         "extern parameter %S has type %T, which cannot cross the native boundary; a function an extern takes has at most %zu parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void",
                         param_name, ty, MAX_CALLBACK_PARAMS);
      }
    } else if (ty != MS_TY_NONE && !holds_invalid(types, ty, 6) && !crosses_native(body, ty)) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "extern parameter ");
      ms_strbuild_append(&text, param_name);
      ms_strbuild_append_text(&text, " has type ");
      externs_type_name(body, &text, ty);
      ms_strbuild_append_text(&text, ", which cannot cross the native boundary; an extern takes sized numbers, Bool, "
                                     "String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of "
                                     "them");
      externs_report(body, param->pos, text);
    } else if (ty != MS_TY_NONE) {
      externs_check_nested_ptr(body, param->pos, ty);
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
  return (externs_c_value(body, element) && !externs_is_raw_ptr(types, element) &&
          !has_nested_nonnull_ptr(types, element)) ||
         body_is_c_struct(body, element);
}

void body_check_ptr_access(Body *body, const MsExpr *callee, MsTy receiver) {
  const MsTyTable *types = &body->program->types;
  if (!externs_is_raw_ptr(types, receiver)) {
    return;
  }
  const MsSpan operation = ms_names_span(body->program->names, callee->u.member.name);
  const MsTy element = ms_ty_args(types, receiver)[0];
  const bool in_c_std =
      ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[body->module].id), "@std/c.ms");
  if ((!ms_span_is_text(operation, "read") && !ms_span_is_text(operation, "copy")) ||
      c_pointee_ok(body, element) || (in_c_std && ms_ty_kind(types, element) == MS_TY_VARIABLE)) {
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

static bool is_ptr_chain_method(const Body *body, const MsExpr *callee) {
  if (callee->kind == MS_E_APPLY) {
    callee = callee->u.apply.left;
  }
  if (callee->kind != MS_E_MEMBER) {
    return false;
  }
  const MsSpan name = ms_names_span(body->program->names, callee->u.member.name);
  return ms_span_is_text(name, "as_const");
}

bool body_is_c_call(const Body *body, MsRef ref, bool c_fn) {
  if (c_fn) { /* a call through a `CFn` reads its arguments as an `extern fn` call does */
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
  while (cur != NULL && cur->kind == MS_E_CALL && is_ptr_chain_method(body, cur->u.call.callee)) {
    const MsExpr *mc = cur->u.call.callee;
    if (mc->kind == MS_E_APPLY) {
      mc = mc->u.apply.left;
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
  return ms_span_is_text(ms_names_span(body->program->names, body->program->modules.ptr[sym->module].id), "@std/c.ms") &&
         ms_span_is_text(ms_names_span(body->program->names, sym->name), name);
}

bool body_is_c_memory(const Body *body, MsTy ty) {
  return is_c_module_type(body, ty, "CMemory");
}

/* A type C promotes variadic arguments to: 32- and 64-bit integers, Float64, or a C pointer. */
static bool c_variadic_type(const Body *body, MsTy ty) {
  static const char *const ALLOWED[] = {"Int", "Int32", "Int64", "UInt32", "UInt64", "Float", "Float64"};
  const MsTyTable *types = &body->program->types;
  if (externs_is_raw_ptr(types, ty) || is_nullable_ptr(types, ty)) {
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
      body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value, target->c_fn);
      /* a literal has C's own type: `int` for an integer, `double` for a fraction */
      ty = body_expr(body, arg->value, body_c_literal_type(body, arg->value));
      body->c_ptr_arg = c_ptr_before;
      if ((ty == MS_TY_NONE || ms_ty_is_invalid(types, ty)) && body->program->diagnostics.len == diagnostics_before) {
        ms_check_reportf(body->program, body->module, arg->value->pos, MS_CHECK_TYPE,
                         "this variadic argument has no C type; give it one with a typed local, e.g. `x CInt := 1`, and pass that");
      }
      if (ty != MS_TY_NONE && !ms_ty_is_invalid(types, ty) && !c_variadic_type(body, ty)) {
        ms_check_reportf(body->program, body->module, arg->value->pos, MS_CHECK_TYPE,
                         "variadic argument has type %T, which C does not pass through `...`; use Int32, UInt32, Int64, UInt64, Float64, or a Ptr/ConstPtr (C promotes narrower numbers, so widen first)",
                         ty);
      }
    }
    const MsName none = ms_names_intern(body->program->names, ms_span_of_text("_"));
    ms_ty_param_list_push(&params, (MsTyParam){.name = none, .ty = ty, .flags = MS_PARAM_POSITIONAL});
  }
  if (written <= fixed) {
    ms_ty_param_list_free(&params);
    return;
  }
  target->sig = ms_ty_function(types, body->program->names, params.ptr, (uint32_t)params.len,
                               ms_ty_result(types, target->sig), false);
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
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "`c_fn` needs a top-level function; C has no place to keep a closure's captures, so pass state through a `Ptr[Void]` argument");
    return;
  }
  body_check_c_signature(body, expr->pos, "c_fn", arg_tys[0]);
}

/* Reports each parameter and the result of function type `fn_ty` that C cannot pass, for the operation `name`. */
void body_check_c_signature(Body *body, MsPos pos, const char *name, MsTy fn_ty) {
  const MsTyTable *types = &body->program->types;
  const MsTyParam *params = ms_ty_params(types, fn_ty);
  for (size_t index = 0; index < ms_ty_param_count(types, fn_ty); index++) {
    if (!holds_invalid(types, params[index].ty, 4) && !externs_c_value(body, params[index].ty)) {
      ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                       "`%s` parameter type %T is not a C value (a number, `Bool`, `Ptr`, or `ConstPtr`)",
                       name, params[index].ty);
    }
  }
  const MsTy result = ms_ty_result(types, fn_ty);
  if (result != MS_TY_NONE && !holds_invalid(types, result, 4) && !ms_ty_is(types, result, MS_BUILTIN_Void) &&
      !externs_c_value(body, result)) {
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
  if (ref.owner != MS_TY_NONE && externs_is_raw_ptr(types, ref.owner) && externs_is_raw_ptr(types, result)) {
    return;
  }
  if (ref.owner != MS_TY_NONE &&
      (is_c_module_type(body, ref.owner, "CStr") || is_c_module_type(body, ref.owner, "CWStr") ||
       is_c_module_type(body, ref.owner, "CMemory"))) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_MEMBER &&
        ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), "pointer")) {
      if (expr != body->c_ptr_arg) {
        ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                         "`.pointer()` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps");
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
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "`%S` needs a C value or C struct, not %T", name, type_args[0]);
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
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "`%S` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps",
                     name);
  }
  if (is_ptr_to && arg_count >= 1 && arg_tys[0] != MS_TY_NONE && !holds_invalid(types, arg_tys[0], 4) &&
      !c_pointee_ok(body, arg_tys[0])) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                     "`%S` needs a C value or C struct, not %T", name, arg_tys[0]);
  }
  if (is_list && arg_count >= 1 && ms_ty_is(types, arg_tys[0], MS_BUILTIN_List) &&
      ms_ty_arg_count(types, arg_tys[0]) == 1) {
    const MsTy elem = ms_ty_args(types, arg_tys[0])[0];
    if (!holds_invalid(types, elem, 4) &&
        (!externs_c_value(body, elem) || externs_is_raw_ptr(types, elem) || has_nested_nonnull_ptr(types, elem))) {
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
  const MsCheckProgram *program = body->program;
  return symbol->kind == MS_SYMBOL_FN && symbol->decl != NULL && symbol->decl->kind == MS_D_FN &&
         symbol->decl->u.fn.bodiless &&
         ms_span_is_text(ms_names_span(program->names, program->modules.ptr[symbol->module].id), "@std/c.ms");
}

void body_check_c_construct(Body *body, MsPos pos, MsTy ty) {
  const MsDef *def = body_def(body, ty);
  const bool c_pointer = externs_is_raw_ptr(&body->program->types, ty) ||
                         (def != NULL && ms_ty_kind(&body->program->types, ty) == MS_TY_NATIVE &&
                          ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module));
  if (!c_pointer || body->quiet) {
    return;
  }
  ms_check_reportf(body->program, body->module, pos, MS_CHECK_TYPE,
                   "%S is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?",
                   ms_names_span(body->program->names, ms_ty_row(&body->program->types, ty)->name));
}
