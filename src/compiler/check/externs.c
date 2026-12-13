/* compiler/check/externs.c: checking user `extern fn`s, C structs/unions/arrays, pointers, and `@std/c.ms` calls. */
#include "abi/c_layout.h"
#include "compiler/check/check_internal.h"
#include "compiler/syntax/parse.h"

static const char *const CROSSES = "sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them";
static const char *const C_TAKES = ", which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C structs (extern types with fields)";
enum { MAX_CALLBACK_PARAMS = 6, MAX_C_STRUCT_BYTES = 16 };

typedef struct Within { const MsDef *def; const struct Within *up; } Within;

static bool is_std_c_module(const Body *body, uint32_t mod) { return ms_check_name_is(body->program, body->program->modules.ptr[mod].id, "@std/c.ms"); }
static bool user_extern(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types; const MsDef *def = body_def(body, ty);
  return ms_ty_kind(t, ty) == MS_TY_NATIVE && ms_ty_arg_count(t, ty) == 0 && def != NULL && ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module);
}
static bool is_nullable_ptr(const MsTyTable *t, MsTy ty) { const MsTy in = ms_ty_unwrap_nullable(t, ty); return in != MS_TY_NONE && body_is_raw_ptr(t, in); }
static MsTy ptr_pointee(const MsTyTable *t, MsTy ty) {
  const MsTy in = ms_ty_unwrap_nullable(t, ty);
  if (in != MS_TY_NONE && body_is_raw_ptr(t, in)) ty = in;
  return body_is_raw_ptr(t, ty) ? ms_ty_args(t, ty)[0] : MS_TY_NONE;
}
static bool c_scalar_value(const MsTyTable *t, MsTy ty) { const MsBuiltin b = ms_ty_builtin(t, ty); return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_Bool; }
static bool c_ptr_target_ok(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_is_invalid(t, ty) || ms_ty_kind(t, ty) == MS_TY_VARIABLE) return true;
  if (body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty)) return c_ptr_target_ok(body, ptr_pointee(t, ty));
  const MsDef *def = body_def(body, ty);
  const bool opaque = ms_ty_kind(t, ty) == MS_TY_NATIVE && ms_ty_arg_count(t, ty) == 0 && def != NULL && def->symbol != 0;
  return c_scalar_value(t, ty) || body_is_c_struct(body, ty) || opaque || ms_ty_is(t, ty, MS_BUILTIN_Void);
}
static bool has_nested_nonnull_ptr(const MsTyTable *t, MsTy ty) {
  const MsTy in = ptr_pointee(t, ty);
  return in != MS_TY_NONE && (body_is_raw_ptr(t, in) || has_nested_nonnull_ptr(t, in));
}
static bool c_value(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty)) return c_ptr_target_ok(body, ptr_pointee(t, ty));
  return ms_ty_is(t, ty, MS_BUILTIN_CFn) || c_scalar_value(t, ty);
}
static bool crosses_element(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  return c_value(body, ty) || ms_ty_is(t, ty, MS_BUILTIN_String) || ms_ty_is(t, ty, MS_BUILTIN_Bytes) || user_extern(body, ty);
}
static bool crosses_native(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (body_is_c_struct(body, ty)) return true;
  if (ms_ty_is(t, ty, MS_BUILTIN_List) && ms_ty_arg_count(t, ty) == 1) return crosses_element(body, ms_ty_args(t, ty)[0]);
  return crosses_element(body, ty);
}
static void append_c_type_name(const Body *body, MsStrBuild *out, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty)) ms_ty_show(out, body->program->names, t, ty);
  else ms_strbuild_append(out, ms_check_span(body->program, ms_ty_row(t, ty)->name));
}
static void report_c_type(Body *body, MsPos pos, MsCode code, MsStrBuild *head, MsTy ty, const char *tail) {
  append_c_type_name(body, head, ty);
  ms_strbuild_append_text(head, tail);
  ms_check_report(body->program, body->module, pos, code, ms_strbuild_finish(head));
}
static void check_nested_ptr(Body *body, MsPos pos, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  for (MsTy cur = ty, in; (in = ptr_pointee(t, cur)) != MS_TY_NONE; cur = in) {
    if (body_is_raw_ptr(t, in)) { body_reportf(body, pos, MS_CHECK_TYPE, "nested C pointer %T must be nullable; write %T? inside the pointer", ty, in); return; }
  }
}
static bool is_c_module_type(const Body *body, MsTy ty, const char *name) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE) return false;
  const MsSymbol *sym = &body->program->symbols.ptr[def->symbol];
  return is_std_c_module(body, sym->module) && ms_check_name_is(body->program, sym->name, name);
}
static bool is_c_module_wrapper(const Body *body, MsTy ty, MsTy *inner_out) {
  const MsTyTable *t = &body->program->types;
  if (ms_ty_arg_count(t, ty) != 1 || (!is_c_module_type(body, ty, "CErrno") && !is_c_module_type(body, ty, "CLastError"))) return false;
  if (inner_out != NULL) *inner_out = ms_ty_args(t, ty)[0];
  return true;
}

/* ---- C structs, unions and fixed-size arrays ---- */

bool body_is_c_struct(const Body *body, MsTy ty) {
  const MsDef *def = body_def(body, ty); uint32_t len = 0;
  if (ms_ty_array(&body->program->types, ty, &len, NULL)) return len > 0;
  return def != NULL && ms_ty_kind(&body->program->types, ty) == MS_TY_TYPE && def->symbol != 0 &&
         ms_check_decl_is_c_struct(body->program->symbols.ptr[def->symbol].decl);
}

static uint32_t c_size(const Body *body, MsTy ty, uint32_t *align, const Within *up) {
  const MsTyTable *t = &body->program->types;
  if (!body_is_c_struct(body, ty)) {
    if (!c_value(body, ty)) return 0;
    const MsBuiltin b = ms_ty_builtin(t, ty);
    *align = (b == MS_BUILTIN_Bool || b == MS_BUILTIN_Int8 || b == MS_BUILTIN_UInt8) ? 1
           : (b == MS_BUILTIN_Int16 || b == MS_BUILTIN_UInt16) ? 2
           : (b == MS_BUILTIN_Int32 || b == MS_BUILTIN_UInt32 || b == MS_BUILTIN_Float32) ? 4 : 8;
    return *align;
  }
  uint32_t len = 0; MsTy elem = MS_TY_NONE;
  if (ms_ty_array(t, ty, &len, &elem)) {
    uint32_t ea = 1; const uint32_t eb = c_size(body, elem, &ea, up);
    if (eb == 0) return 0;
    *align = ea; return eb * len;
  }
  const MsDef *def = body_def(body, ty);
  for (const Within *at = up; at != NULL; at = at->up) if (at->def == def) return 0;
  const Within here = {def, up};
  const MsDecl *decl = def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
  const bool is_u = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union;
  const bool is_p = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.packed;
  AbiCAgg agg = abi_c_agg(is_u ? ABI_C_UNION : is_p ? ABI_C_PACKED : ABI_C_STRUCT);
  for (size_t i = 0; i < def->fields.len; i++) {
    uint32_t fa = 1; const uint32_t bytes = c_size(body, def->fields.ptr[i].ty, &fa, &here);
    if (bytes == 0) return 0;
    (void)abi_c_field(&agg, bytes, fa);
  }
  *align = agg.align; return abi_c_size(&agg);
}

static bool c_struct_holds(const Body *body, MsTy ty, const MsDef *target, const Within *up) {
  MsTy elem = MS_TY_NONE;
  if (ms_ty_array(&body->program->types, ty, NULL, &elem)) return c_struct_holds(body, elem, target, up);
  const MsDef *def = body_def(body, ty);
  if (def == NULL || !body_is_c_struct(body, ty)) return false;
  if (def == target) return true;
  for (const Within *at = up; at != NULL; at = at->up) if (at->def == def) return false;
  const Within here = {def, up};
  for (size_t i = 0; i < def->fields.len; i++) if (c_struct_holds(body, def->fields.ptr[i].ty, target, &here)) return true;
  return false;
}

MsTy body_c_array_list_literal(Body *body, const MsExpr *expr, MsTy expected) {
  uint32_t len = 0; MsTy elem = MS_TY_NONE;
  if (!body_c_array_info(body, expected, &len, &elem)) return MS_TY_NONE;
  if (expr->u.list.len != len && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "fixed-size array %T expects %u elements, found %u", expected, len, expr->u.list.len);
  for (uint32_t i = 0; i < expr->u.list.len; i++) (void)body_expect(body, expr->u.list.ptr[i], elem, (Context){0});
  return expected;
}

bool body_c_array_call(Body *body, const MsExpr *call, MsTy *result) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER) return false;
  const MsSpan mname = ms_check_span(body->program, callee->u.member.name);
  const bool is_len = ms_span_is_text(mname, "length"), is_set = ms_span_is_text(mname, MS_INDEX_SET);
  if (!is_len && !is_set) return false;
  MsTy elem = MS_TY_NONE;
  if (!body_c_array_info(body, body_quiet_expr(body, callee->u.member.left, MS_TY_NONE), NULL, &elem)) return false;
  (void)body_expr(body, callee->u.member.left, MS_TY_NONE);
  if (!is_set) {
    if (call->u.call.args.len != 0 && !body->quiet) body_reportf(body, call->pos, MS_CHECK_TYPE, "length() takes no arguments");
    *result = body_primitive(body, MS_BUILTIN_Int);
    return true;
  }
  if (!body->quiet) {
    const MsExpr *root = callee->u.member.left; MsExpr *container = NULL, *key = NULL;
    while (root != NULL) {
      if (root->kind == MS_E_MEMBER) root = root->u.member.left;
      else if (ms_expr_index(root, &container, &key)) root = container;
      else break;
    }
    const MsLocal *local = root != NULL && root->kind == MS_E_NAME ? body_find_local(body, root->u.sym) : NULL;
    if (local != NULL && !local->is_var) body_reportf(body, call->pos, MS_CODE(3060, 0), "cannot assign through immutable binding %N; declare it with 'var %N = ...'", local->name, local->name);
    else if (local == NULL) body_reportf(body, call->pos, MS_CHECK_TYPE, "cannot assign to element of a non-mutable fixed-size array");
  }
  if (call->u.call.args.len >= 2) {
    (void)body_expect(body, call->u.call.args.ptr[0].value, body_primitive(body, MS_BUILTIN_Int), (Context){0});
    (void)body_expect(body, call->u.call.args.ptr[1].value, elem, (Context){0});
  }
  *result = body_primitive(body, MS_BUILTIN_Void);
  return true;
}

bool body_array_fill(Body *body, const MsExpr *call, MsTy *result) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_APPLY || callee->u.apply.types.len != 1 || callee->u.apply.types.ptr[0]->kind != MS_TYPE_ARRAY ||
      callee->u.apply.left->kind != MS_E_NAME) return false;
  MsTyList args = {0}; body_resolve_type_args(body, callee->u.apply.types.ptr, 1, &args);
  const MsTy array = args.len == 1 ? args.ptr[0] : MS_TY_NONE; ms_ty_list_free(&args);
  MsTy elem = MS_TY_NONE; *result = MS_TY_NONE;
  const bool simd = array != MS_TY_NONE && ms_ty_is(&body->program->types, array, MS_BUILTIN_Simd);
  if (simd) elem = ms_ty_args(&body->program->types, array)[0];
  if (array == MS_TY_NONE || (!simd && !ms_ty_array(&body->program->types, array, NULL, &elem))) return true;
  const MsArg *given_ptr = call->u.call.args.ptr; const uint32_t given_len = (uint32_t)call->u.call.args.len;
  const bool shaped = given_len == 1 && given_ptr[0].has_name && ms_check_name_is(body->program, given_ptr[0].name, "fill");
  if (!shaped && !body->quiet) body_reportf(body, call->pos, MS_CHECK_TYPE, "%T is built with one argument, `fill: value`", array);
  for (uint32_t i = 0; i < given_len; i++) (void)body_expect(body, given_ptr[i].value, elem, (Context){0});
  if (shaped && !simd && !ms_check_property(body->program, elem, MS_PROPERTY_CLONABLE) && !body->quiet) {
    body_reportf(body, call->pos, MS_CHECK_TYPE, "fill copies its value into every element, but %T cannot be cloned", elem);
  }
  body_set_type(body, callee->id, array);
  if (shaped) {
    MsCallArg *arg = MS_ARENA_NEW(&body->program->arena, MsCallArg);
    *arg = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, given_ptr[0].value->id}, .label = given_ptr[0].name, .flags = MS_PARAM_MOVE};
    ms_facts_add_call(body->facts, &(MsCall){.node = call->id, .callee_ty = array, .args = arg, .arg_count = 1, .constructor = true});
  }
  *result = array; return true;
}

void body_check_c_struct(Body *body, const MsDecl *decl, const MsSymbol *symbol) {
  const MsDef *def = symbol != NULL && symbol->ty != MS_TY_NONE ? body_def(body, symbol->ty) : NULL;
  if (def == NULL || body->quiet) return;
  if (decl->u.type.is_union && def->fields.len == 0) { body_reportf(body, decl->pos, MS_CHECK_TYPE, "extern union %N must have at least one field", decl->u.type.name); return; }
  const MsTyTable *t = &body->program->types;
  for (size_t i = 0; i < def->fields.len && i < decl->u.type.fields.len; i++) {
    const MsParam *af = decl->u.type.fields.ptr[i]; const MsTy field = def->fields.ptr[i].ty; MsTy checked = field;
    while (body_c_array_info(body, checked, NULL, &checked)) {}
    if (checked == MS_TY_NONE || ms_ty_is_invalid(t, checked)) continue;
    if (af->ty != NULL && af->ty->is_ref) {
      body_reportf(body, af->pos, MS_CHECK_TYPE, "field %N of C struct %N borrows its value, which C cannot hold; store the value by copy or through a Ptr", def->fields.ptr[i].name, decl->u.type.name);
    } else if (body_is_raw_ptr(t, checked)) {
      body_reportf(body, af->pos, MS_CHECK_TYPE, "field %N of C struct %N has non-null pointer type %T; zero-initialized C structs hold null, so write %T?", def->fields.ptr[i].name, decl->u.type.name, checked, checked);
    } else if (body_is_c_struct(body, field) && c_struct_holds(body, field, def, NULL)) {
      body_reportf(body, af->pos, MS_CHECK_TYPE, "C struct %N holds itself through field %N, so it would be infinitely large; hold the other struct through a Ptr", decl->u.type.name, def->fields.ptr[i].name);
    } else if (c_value(body, checked) || body_is_c_struct(body, checked)) check_nested_ptr(body, af->pos, checked);
    else {
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(body->program, &text, "field %N of C struct %N has type ", def->fields.ptr[i].name, decl->u.type.name);
      report_c_type(body, af->pos, MS_CHECK_TYPE, &text, checked, ", which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr and other C structs (extern types with fields)");
    }
  }
}

/* ---- extern function checking ---- */

static void check_c_fn_slot(Body *body, MsPos pos, MsName fn_name, MsTy ty, MsSpan pname) {
  const MsTyTable *t = &body->program->types; uint32_t align = 1, bytes = 0;
  const MsCode code = pname.len != 0 ? MS_CODE(3000, 18) : MS_CHECK_TYPE;
  if (ty != MS_TY_NONE && body_is_c_struct(body, ty) && (bytes = c_size(body, ty, &align, NULL)) > MAX_C_STRUCT_BYTES) {
    MsStrBuild text = ms_strbuild_new();
    ms_check_appendf(body->program, &text, "extern fn %N %s", fn_name, pname.len != 0 ? "passes parameter" : "returns");
    if (pname.len != 0) ms_check_appendf(body->program, &text, " %S as", pname);
    ms_strbuild_append_text(&text, " C struct "); append_c_type_name(body, &text, ty);
    ms_strbuild_printf(&text, " by value, but it is %u bytes; a C struct crosses by value only up to %u bytes, and a bigger one goes through a Ptr[", bytes, MAX_C_STRUCT_BYTES);
    report_c_type(body, pos, code, &text, ty, "]");
  }
  if (ty != MS_TY_NONE && !(c_value(body, ty) || body_is_c_struct(body, ty) || user_extern(body, ty) || ms_ty_is(t, ty, MS_BUILTIN_Void))) {
    MsStrBuild text = ms_strbuild_new();
    if (pname.len != 0) ms_check_appendf(body->program, &text, "extern fn %N passes a C struct by value, so it is a C function, and its parameter %S has type ", fn_name, pname);
    else ms_check_appendf(body->program, &text, "extern fn %N passes a C struct by value, so it is a C function, and its result has type ", fn_name);
    report_c_type(body, pos, code, &text, ty, C_TAKES);
  }
}

static void check_result(Body *body, const MsFunc *func, MsTy result) {
  const MsTyTable *t = &body->program->types; const MsPos pos = func->result->pos;
  MsTy errno_inner = MS_TY_NONE;
  if (is_c_module_wrapper(body, result, &errno_inner)) {
    if (ms_ty_is(t, errno_inner, MS_BUILTIN_Void)) body_reportf(body, pos, MS_CHECK_TYPE, "extern result %T cannot wrap Void; wrap the C return value type instead", result);
    else if (body_is_raw_ptr(t, errno_inner)) body_reportf(body, pos, MS_CHECK_TYPE, "extern result has non-null pointer type %T; C may return null, so write %T?", errno_inner, errno_inner);
    else if (!c_value(body, errno_inner) && !body_is_c_struct(body, errno_inner)) body_reportf(body, pos, MS_CHECK_TYPE, "extern result %T wraps non-C type %T; CErrno and CLastError wrap sized numbers, Int, Float, Bool, nullable Ptr/ConstPtr, or C structs", result, errno_inner);
    else check_nested_ptr(body, pos, errno_inner);
    return;
  }
  if (body_is_raw_ptr(t, result)) { body_reportf(body, pos, MS_CHECK_TYPE, "extern result has non-null pointer type %T; C may return null, so write %T?", result, result); return; }
  const MsTy ok = ms_ty_unwrap_result(t, result);
  if (ok != MS_TY_NONE && ms_check_is_user_module(body->program, body->module)) {
    body_reportf(body, pos, MS_CHECK_TYPE, "an extern cannot return a result: C has no Error to return; return the C value (CErrno[%T] keeps errno) and build the Error in a Manuscript function that calls it", ok);
    return;
  }
  const MsTy check_ty = ok != MS_TY_NONE ? ok : result;
  const bool bad = ok != MS_TY_NONE ? (!ms_ty_is(t, ok, MS_BUILTIN_Void) && (!crosses_native(body, ok) || body_is_c_struct(body, ok)))
                                    : (!ms_ty_is(t, result, MS_BUILTIN_Void) && !crosses_native(body, result));
  if (bad) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, ok != MS_TY_NONE ? "extern Result value has type " : "extern result has type ");
    append_c_type_name(body, &text, check_ty);
    ms_strbuild_printf(&text, ", which cannot cross the native boundary; %s %s, or Void", ok != MS_TY_NONE ? "an extern Result holds" : "an extern returns", CROSSES);
    ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  } else if (ok == MS_TY_NONE) check_nested_ptr(body, pos, result);
}

static void check_c_function(Body *body, const MsFunc *func, MsTy fn_ty) {
  const MsTyTable *t = &body->program->types; const size_t count = ms_ty_param_count(t, fn_ty);
  MsTy result = ms_ty_row(t, fn_ty)->result, errno_inner = MS_TY_NONE;
  if (result != MS_TY_NONE && is_c_module_wrapper(body, result, &errno_inner)) result = errno_inner;
  bool any = result != MS_TY_NONE && body_is_c_struct(body, result);
  for (size_t i = 0; i < count && !any; i++) any = body_is_c_struct(body, ms_ty_params(t, fn_ty)[i].ty);
  if (!any) return;
  for (uint32_t i = 0; i < func->params.len && i < count; i++) check_c_fn_slot(body, func->params.ptr[i]->pos, func->name, ms_ty_params(t, fn_ty)[i].ty, ms_check_span(body->program, func->params.ptr[i]->name));
  if (func->result != NULL) check_c_fn_slot(body, func->result->pos, func->name, result, (MsSpan){0});
}

void body_check_extern(Body *body, const MsDecl *decl, MsTy fn_ty) {
  const MsFunc *func = &decl->u.fn; const MsTyTable *t = &body->program->types;
  if (body->quiet || !ms_check_is_user_module(body->program, body->module)) return;
  const MsSpan name = ms_check_span(body->program, func->name);
  if (ms_span_starts_with_text(name, "msrt_") || ms_span_starts_with_text(name, "msstd_")) {
    body_reportf(body, decl->pos, MS_CHECK_TYPE, "extern fn %S names a runtime-internal symbol; msrt_ and msstd_ natives are reserved for bundled standard modules, so call the standard library instead", name);
  }
  if (func->type_params.len != 0) body_reportf(body, decl->pos, MS_CHECK_TYPE, "an extern fn cannot be generic; declare the concrete types the native symbol takes");
  const size_t count = ms_ty_param_count(t, fn_ty);
  for (uint32_t i = 0; i < func->params.len && i < count; i++) {
    const MsParam *p = func->params.ptr[i]; const MsTy ty = ms_ty_params(t, fn_ty)[i].ty; const MsSpan pname = ms_check_span(body->program, p->name);
    if (p->is_mutable) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S cannot be var; a native borrows its arguments", pname);
    else if ((p->moving && (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION)) || p->holding) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S cannot be %s; a native borrows its arguments", pname, p->moving ? "move" : "hold");
    else if (p->def != NULL && !p->implied_default) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S cannot have a default; the native symbol takes every argument", pname);
    else if (ty != MS_TY_NONE && ms_ty_kind(t, ty) == MS_TY_FUNCTION) {
      const MsTy r = ms_ty_row(t, ty)->result;
      bool ok = ms_ty_param_count(t, ty) <= MAX_CALLBACK_PARAMS && (r == MS_TY_NONE || ms_ty_is(t, r, MS_BUILTIN_Void) || (crosses_element(body, r) && !user_extern(body, r)));
      for (size_t a = 0; ok && a < ms_ty_param_count(t, ty); a++) ok = crosses_element(body, ms_ty_params(t, ty)[a].ty);
      if (!ok) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S has type %T, which cannot cross the native boundary; a function an extern takes has at most %zu parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void", pname, ty, (size_t)MAX_CALLBACK_PARAMS);
    } else if (ty != MS_TY_NONE && !ms_ty_has_invalid(t, ty) && !crosses_native(body, ty)) {
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(body->program, &text, "extern parameter %S has type ", pname);
      report_c_type(body, p->pos, MS_CODE(3000, 18), &text, ty, ", which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them");
    } else if (ty != MS_TY_NONE) check_nested_ptr(body, p->pos, ty);
  }
  const MsTy result = ms_ty_row(t, fn_ty)->result;
  if (func->result != NULL && result != MS_TY_NONE && !ms_ty_has_invalid(t, result)) check_result(body, func, result);
  check_c_function(body, func, fn_ty);
}

/* ---- C pointers, variadic C calls & @std/c.ms checks ---- */

static bool c_pointee_ok(const Body *body, MsTy elem) {
  const MsTyTable *t = &body->program->types;
  return (c_value(body, elem) && !body_is_raw_ptr(t, elem) && !has_nested_nonnull_ptr(t, elem)) || body_is_c_struct(body, elem);
}

void body_check_ptr_access(Body *body, const MsExpr *callee, MsTy receiver) {
  const MsTyTable *t = &body->program->types;
  if (!body_is_raw_ptr(t, receiver)) return;
  const MsSpan op = ms_check_span(body->program, callee->u.member.name);
  const MsTy elem = ms_ty_args(t, receiver)[0];
  if (!(ms_span_is_text(op, "read") || ms_span_is_text(op, "write") || ms_span_is_text(op, "copy")) || c_pointee_ok(body, elem) ||
      (is_std_c_module(body, body->module) && ms_ty_kind(t, elem) == MS_TY_VARIABLE)) return;
  body_reportf(body, callee->pos, MS_CHECK_TYPE, "%s.%S needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but %T points at %T",
               ms_ty_is(t, receiver, MS_BUILTIN_ConstPtr) ? "ConstPtr" : "Ptr", op, receiver, elem);
}

static const MsSymbol *symbol_for_decl(const Body *body, MsNodeRef decl) {
  const MsSymbolId id = ms_check_decl_symbol(body->program, decl.module, decl.node);
  return id != 0 ? &body->program->symbols.ptr[id] : NULL;
}

bool body_is_c_call(const Body *body, MsRef ref, bool c_fn) {
  if (c_fn) return true;
  const MsSymbol *sym = ref.kind == MS_REF_NATIVE ? symbol_for_decl(body, ref.decl) : NULL;
  return sym != NULL && sym->kind == MS_SYMBOL_FN && sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->u.fn.external;
}

const MsExpr *body_c_ptr_arg_root(const Body *body, MsRef ref, const MsExpr *expr, bool c_fn) {
  if (!body_is_c_call(body, ref, c_fn)) return NULL;
  const MsExpr *cur = expr;
  while (cur != NULL && cur->kind == MS_E_CALL) {
    const MsExpr *mc = cur->u.call.callee;
    if (mc->kind == MS_E_APPLY) mc = mc->u.apply.left;
    if (mc->kind != MS_E_MEMBER || !ms_check_name_is(body->program, mc->u.member.name, "as_const")) break;
    cur = mc->u.member.left;
  }
  return cur != NULL && cur->kind == MS_E_CALL ? cur : NULL;
}

bool body_is_c_memory(const Body *body, MsTy ty) { return is_c_module_type(body, ty, "CMemory"); }

static bool is_c_vararg_number(MsBuiltin b) { return (ms_builtin_is_int(b) && b != MS_BUILTIN_UInt) || ms_builtin_is_float(b); }

void body_extend_variadic(Body *body, const MsExpr *call, Target *target) {
  if (target->ref.kind != MS_REF_NATIVE) return;
  const MsSymbol *sym = symbol_for_decl(body, target->ref.decl);
  if (sym == NULL || sym->kind != MS_SYMBOL_FN || sym->decl == NULL || sym->decl->kind != MS_D_FN || !sym->decl->u.fn.external || !sym->decl->u.fn.variadic) return;
  MsTyTable *t = &body->program->types;
  const size_t fixed = ms_ty_param_count(t, target->sig); const uint32_t written = call->u.call.args.len;
  MsTyParamList params = {0};
  for (size_t at = 0; at < fixed; at++) ms_ty_param_list_push(&params, ms_ty_params(t, target->sig)[at]);
  for (uint32_t at = (uint32_t)fixed; at < written; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at]; MsTy ty = MS_TY_NONE; const size_t before = body->program->diagnostics.len;
    if (!arg->has_name) {
      const MsExpr *prev = body->c_ptr_arg;
      body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value, target->c_fn);
      ty = body_expr(body, arg->value, body_c_literal_type(body, arg->value));
      body->c_ptr_arg = prev;
      if ((ty == MS_TY_NONE || ms_ty_is_invalid(t, ty)) && body->program->diagnostics.len == before) {
        body_reportf(body, arg->value->pos, MS_CHECK_TYPE, "this variadic argument has no C type; give it one with a typed local, e.g. `x CInt := 1`, and pass that");
      }
      if (ty != MS_TY_NONE && !ms_ty_is_invalid(t, ty) && !(body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty) || is_c_vararg_number(ms_ty_builtin(t, ty)))) {
        body_reportf(body, arg->value->pos, MS_CHECK_TYPE, "variadic argument has type %T, which C does not pass through `...`; use a number (Int8 to Int64, UInt8 to UInt64, Float32, Float64) or a Ptr/ConstPtr", ty);
      }
    }
    ms_ty_param_list_push(&params, (MsTyParam){.name = ms_check_intern(body->program, "_"), .ty = ty, .flags = MS_PARAM_POSITIONAL});
  }
  if (written > fixed) target->sig = ms_ty_function(t, body->program->names, params.ptr, (uint32_t)params.len, ms_ty_result(t, target->sig), false);
  ms_ty_param_list_free(&params);
}

void body_check_c_signature(Body *body, MsPos pos, const char *name, MsTy fn_ty) {
  const MsTyTable *t = &body->program->types; const MsTyParam *params = ms_ty_params(t, fn_ty);
  for (size_t i = 0; i < ms_ty_param_count(t, fn_ty); i++) {
    if (!ms_ty_has_invalid(t, params[i].ty) && !c_value(body, params[i].ty)) {
      body_reportf(body, pos, MS_CODE(3000, 18), "`%s` parameter type %T is not a C value (a number, `Bool`, `Ptr`, or `ConstPtr`)", name, params[i].ty);
    }
  }
  const MsTy res = ms_ty_result(t, fn_ty);
  if (res != MS_TY_NONE && !ms_ty_has_invalid(t, res) && !ms_ty_is(t, res, MS_BUILTIN_Void) && !c_value(body, res)) {
    body_reportf(body, pos, MS_CHECK_TYPE, "`%s` result type %T is not a C value (a number, `Bool`, `Ptr`, `ConstPtr`, or `Void`)", name, res);
  }
}

void body_check_c_call(Body *body, const MsExpr *expr, MsRef ref, MsTy result, const MsTy *arg_tys, size_t arg_count, const MsTy *type_args, size_t type_arg_count) {
  if (body->quiet || (ref.kind != MS_REF_NATIVE && ref.kind != MS_REF_FUNCTION && ref.kind != MS_REF_TYPE)) return;
  const MsTyTable *t = &body->program->types;
  if (ref.kind == MS_REF_TYPE) {
    const MsDef *def = body_def(body, result);
    const MsDecl *decl = def != NULL && def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) {
      if (expr->u.call.args.len > 1) body_reportf(body, expr->pos, MS_CHECK_TYPE, "extern union %N constructor takes at most one field; pass 0 arguments or one named field", decl->u.type.name);
      else if (expr->u.call.args.len == 1 && !expr->u.call.args.ptr[0].has_name) body_reportf(body, expr->u.call.args.ptr[0].value->pos, MS_CHECK_TYPE, "extern union %N constructor requires a named field, e.g. %N(field: value)", decl->u.type.name, decl->u.type.name);
    }
    return;
  }
  if (ref.owner != MS_TY_NONE && body_is_raw_ptr(t, ref.owner) && body_is_raw_ptr(t, result)) return;
  if (ref.owner != MS_TY_NONE && (is_c_module_type(body, ref.owner, "CStr") || is_c_module_type(body, ref.owner, "CWStr") || is_c_module_type(body, ref.owner, "CMemory"))) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_MEMBER && ms_check_name_is(body->program, callee->u.member.name, "pointer") && expr != body->c_ptr_arg) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "`.pointer()` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps");
    }
    return;
  }
  const MsSymbol *sym = symbol_for_decl(body, ref.decl);
  if (sym == NULL || !is_std_c_module(body, sym->module)) return;
  const MsSpan name = ms_check_span(body->program, sym->name);
  if (ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align") || ms_span_is_text(name, "c_memory")) {
    if (type_arg_count >= 1 && type_args[0] != MS_TY_NONE && !ms_ty_has_invalid(t, type_args[0]) && ms_ty_kind(t, type_args[0]) != MS_TY_VARIABLE && !c_pointee_ok(body, type_args[0])) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "`%S` needs a C value or C struct, not %T", name, type_args[0]);
    }
    return;
  }
  if (ms_span_is_text(name, "c_fn")) {
    if (arg_count >= 1 && expr->u.call.args.len >= 1 && arg_tys[0] != MS_TY_NONE && !ms_ty_has_invalid(t, arg_tys[0])) {
      const MsExpr *v = expr->u.call.args.ptr[0].value;
      const MsSymbol *fsym = v->kind == MS_E_NAME && body_find_local(body, v->u.sym) == NULL ? body_find_symbol(body, v->u.sym) : NULL;
      if (fsym == NULL || fsym->decl == NULL || fsym->decl->kind != MS_D_FN || ms_ty_kind(t, arg_tys[0]) != MS_TY_FUNCTION) {
        body_reportf(body, expr->pos, MS_CHECK_TYPE, "`c_fn` needs a top-level function; C has no place to keep a closure's captures, so pass state through a `Ptr[Void]` argument");
      } else body_check_c_signature(body, expr->pos, "c_fn", arg_tys[0]);
    }
    return;
  }
  if (!body_is_c_function(body, sym)) return;
  const bool is_ptr = ms_span_is_text(name, "pointer_to") || ms_span_is_text(name, "const_pointer_to");
  const bool is_bytes = ms_span_is_text(name, "bytes_ptr"), is_list = ms_span_is_text(name, "list_ptr");
  if (!is_ptr && !is_bytes && !is_list) return;
  if (expr != body->c_ptr_arg) body_reportf(body, expr->pos, MS_CHECK_TYPE, "`%S` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps", name);
  if (is_ptr && arg_count >= 1 && arg_tys[0] != MS_TY_NONE && !ms_ty_has_invalid(t, arg_tys[0]) && !c_pointee_ok(body, arg_tys[0])) {
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "`%S` needs a C value or C struct, not %T", name, arg_tys[0]);
  }
  if (is_list && arg_count >= 1 && ms_ty_is(t, arg_tys[0], MS_BUILTIN_List) && ms_ty_arg_count(t, arg_tys[0]) == 1) {
    const MsTy elem = ms_ty_args(t, arg_tys[0])[0];
    if (!ms_ty_has_invalid(t, elem) && (!c_value(body, elem) || body_is_raw_ptr(t, elem) || has_nested_nonnull_ptr(t, elem))) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "`list_ptr` needs a List of C values (sized number, Int, Float, Bool, or nullable Ptr/ConstPtr), not %T", elem);
    }
  }
}

void body_report_c_value(Body *body, MsPos pos, MsSpan name) {
  body_reportf(body, pos, MS_CHECK_TYPE, "`%S` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure", name);
}
bool body_is_c_function(const Body *body, const MsSymbol *symbol) {
  return symbol->kind == MS_SYMBOL_FN && symbol->decl != NULL && symbol->decl->kind == MS_D_FN && symbol->decl->u.fn.bodiless && is_std_c_module(body, symbol->module);
}
void body_check_c_construct(Body *body, MsPos pos, MsTy ty) {
  if ((body_is_raw_ptr(&body->program->types, ty) || user_extern(body, ty)) && !body->quiet) {
    body_reportf(body, pos, MS_CHECK_TYPE, "%N is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?", ms_ty_row(&body->program->types, ty)->name);
  }
}
