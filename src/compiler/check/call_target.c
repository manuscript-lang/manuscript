/* compiler/check/call_target.c: the callee of a call.
 *
 * The callee decides the signature: a function or closure, a method found for the receiver's type, a record
 * constructor, or an enum case with a payload. The target records the signature, the type variables to infer,
 * the declared parameters (names and defaults), and how a method takes its receiver. calls.c matches the
 * arguments against it. */
#include "compiler/check/body.h"

#include <string.h>
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/parse.h"

void body_target_free(Target *target) {
  ms_ty_list_free(&target->vars);
  ms_ty_list_free(&target->explicit_args);
  ms_ty_list_free(&target->outer_vars);
  ms_ty_list_free(&target->outer_args);
  ms_strbuild_free(&target->name_text);
}

/* A function type with these parameters returning `result`. */
MsTy body_call_function_type(Body *body, const MsTyParamList *params, MsTy result, bool result_ref) {
  return ms_ty_function(&body->program->types, body->program->names, params->ptr, (uint32_t)params->len, result,
                        result_ref);
}

static void copy_vars(Target *target, const MsTy *vars, size_t count) {
  for (size_t index = 0; index < count; index++) {
    ms_ty_list_push(&target->vars, vars[index]);
  }
}

/* A constructor: the fields (or payload slots) of `owner` are the parameters, the result is `owner`. */
static void constructor_target(Body *body, Target *target, MsTy owner, const MsTyParamList *fields) {
  target->constructor = true;
  target->nominal = owner;
  target->sig = body_call_function_type(body, fields, owner, false);
  const MsDef *def = body_def(body, owner);
  if (def != NULL) {
    copy_vars(target, def->variables.ptr, def->variables.len);
  }
}

static bool symbol_target(Body *body, const MsSymbol *symbol, Target *target) {
  target->ref = body_symbol_ref(body, symbol);
  if (symbol->kind == MS_SYMBOL_TYPE) {
    const MsDef *def = body_def(body, symbol->ty);
    const MsTyKind kind = ms_ty_kind(&body->program->types, symbol->ty);
    if (def != NULL && kind == MS_TY_CONTRACT) {
      target->nominal = symbol->ty; /* the call is reported: an interface is not constructed */
    }
    if (def == NULL || (kind != MS_TY_TYPE && kind != MS_TY_NATIVE)) {
      return false;
    }
    MsTyParamList values = {0};
    if (kind == MS_TY_NATIVE && ms_ty_is(&body->program->types, symbol->ty, MS_BUILTIN_Set) && def->variables.len == 1) {
      /* `Set([1, 2])`: the optional list of the members */
      const MsTy list = body_std_type(body, "List", def->variables.ptr, 1);
      ms_ty_param_list_push(&values, (MsTyParam){.name = ms_names_intern(body->program->names, ms_span_of_text("values")),
                                                 .ty = list, .flags = MS_PARAM_LIFTED});
    }
    constructor_target(body, target, symbol->ty, values.len != 0 ? &values : &def->fields);
    ms_ty_param_list_free(&values);
    target->builtin = kind == MS_TY_NATIVE;
    if (symbol->decl != NULL && symbol->decl->kind == MS_D_TYPE) {
      target->ast = &symbol->decl->u.type.fields;
      target->ast_module = symbol->module;
    }
    return true;
  }
  if (symbol->ty == MS_TY_NONE || ms_ty_kind(&body->program->types, symbol->ty) != MS_TY_FUNCTION) {
    return false;
  }
  target->sig = symbol->ty;
  const MsSpan written = ms_names_span(body->program->names, symbol->name);
  target->constructor = !ms_check_is_user_module(body->program, symbol->module) &&
                        (ms_span_is_text(written, "ok") || ms_span_is_text(written, "error") ||
                         ms_span_is_text(written, "some"));
  copy_vars(target, body->program->symbol_vars.ptr + symbol->var_at, symbol->var_count);
  if (symbol->decl != NULL && symbol->decl->kind == MS_D_FN) {
    target->ast = &symbol->decl->u.fn.params;
    target->ast_module = symbol->module;
  }
  return true;
}

static bool case_target(Body *body, const MsExpr *callee, MsName name, MsTy owner, Target *target) {
  uint32_t index = 0;
  const MsTyCase *kase = body_case_of(body, owner, name, &index);
  if (kase == NULL) {
    body_report_unknown_case(body, callee->pos, name, owner, true);
    return false;
  }
  target->ref = (MsRef){.kind = MS_REF_CASE, .index = index, .owner = owner};
  constructor_target(body, target, owner, &kase->fields);
  const MsSymbol *home = &body->program->symbols.ptr[body_def(body, owner)->symbol];
  if (home->decl != NULL && home->decl->kind == MS_D_ENUM && index < home->decl->u.enumeration.cases.len) {
    target->ast = &home->decl->u.enumeration.cases.ptr[index]->fields;
    target->ast_module = home->module;
  }
  body_set_ref(body, callee->id, target->ref);
  return true;
}

/* The parameters of the function or method a value names, whose defaults a function value keeps. */
static const MsParams *lifted_params(Body *body, const MsExpr *value, MsTy ty, uint32_t *module) {
  *module = body->module;
  if (value->kind == MS_E_APPLY) { /* `value.ok_or[Error]`: the specialization keeps the method's defaults */
    return lifted_params(body, value->u.apply.left, MS_TY_NONE, module);
  }
  if (value->kind == MS_E_MEMBER) {
    const bool quiet = body->quiet;
    body->quiet = true;
    const MsTy receiver = body_expr(body, value->u.member.left, MS_TY_NONE);
    body->quiet = quiet;
    MsMethodMatchList found = {0};
    const MsParams *ast = NULL;
    if (receiver != MS_TY_NONE) {
      ms_check_find_method(body->program, receiver, value->u.member.name, &found);
    }
    const MsTy bound_ty = found.len == 1 ? body_bound_method_type(body, &found.ptr[0], receiver) : MS_TY_NONE;
    if (found.len == 1 && (ty == MS_TY_NONE || bound_ty == ty) && found.ptr[0].entry != NULL) {
      ast = &found.ptr[0].entry->source->func.params;
      *module = found.ptr[0].entry->module;
    }
    if (found.len == 1 && (ty == MS_TY_NONE || bound_ty == ty) && found.ptr[0].entry == NULL && found.ptr[0].operation != NULL &&
        !found.ptr[0].native) {
      /* An interface operation as a value keeps the interface's defaults. */
      const MsMethod *declared = ms_check_operation_declaration(body->program, found.ptr[0].contract, found.ptr[0].operation);
      const MsDef *home = found.ptr[0].contract != MS_TY_NONE ? body_def(body, found.ptr[0].contract) : NULL;
      if (declared != NULL && home != NULL && home->symbol != 0) {
        ast = &declared->func.params;
        *module = body->program->symbols.ptr[home->symbol].module;
      }
    }
    ms_method_match_list_free(&found);
    return ast;
  }
  if (value->kind == MS_E_LAMBDA) {
    return &value->u.lambda.params;
  }
  const MsSymbol *symbol = value->kind == MS_E_NAME && body_find_local(body, value->u.sym) == NULL
                               ? body_find_symbol(body, value->u.sym)
                               : NULL;
  if (symbol == NULL || symbol->decl == NULL || symbol->decl->kind != MS_D_FN || (ty != MS_TY_NONE && ty != symbol->ty)) {
    return NULL;
  }
  *module = symbol->module;
  return &symbol->decl->u.fn.params;
}

const MsParams *body_function_params(Body *body, const MsExpr *value, MsTy ty, uint32_t *module) {
  const MsTyTable *types = &body->program->types;
  return ty != MS_TY_NONE && ms_ty_kind(types, ty) == MS_TY_FUNCTION
             ? lifted_params(body, value, value->kind == MS_E_APPLY ? MS_TY_NONE : ty, module)
             : NULL;
}

/* The parameter names of the interface operation a method value names: a native method keeps no source to read. */
const MsParams *body_function_names(Body *body, const MsExpr *value, MsTy ty) {
  if (value->kind == MS_E_APPLY) {
    return body_function_names(body, value->u.apply.left, MS_TY_NONE);
  }
  if (value->kind != MS_E_MEMBER) {
    return NULL;
  }
  const bool quiet = body->quiet;
  body->quiet = true;
  const MsTy receiver = body_expr(body, value->u.member.left, MS_TY_NONE);
  body->quiet = quiet;
  MsMethodMatchList found = {0};
  const MsParams *names = NULL;
  if (receiver != MS_TY_NONE) {
    ms_check_find_method(body->program, receiver, value->u.member.name, &found);
  }
  if (found.len == 1 && (ty == MS_TY_NONE || body_bound_method_type(body, &found.ptr[0], receiver) == ty) &&
      found.ptr[0].entry == NULL && found.ptr[0].operation != NULL) {
    const MsMethod *declared = ms_check_operation_declaration(body->program, found.ptr[0].contract, found.ptr[0].operation);
    names = declared == NULL ? NULL : &declared->func.params;
  }
  ms_method_match_list_free(&found);
  return names;
}

/* Whether `value` is `opt.ok_or` of a nullable (with or without type arguments): its `cause` may be left out, and a call
 * that does fills it with the `Error` "missing value at <file>:<line>". */
static bool is_ok_or_value(Body *body, const MsExpr *value) {
  const MsExpr *member = value->kind == MS_E_APPLY ? value->u.apply.left : value;
  if (member->kind != MS_E_MEMBER || !ms_span_is_text(ms_names_span(body->program->names, member->u.member.name), "ok_or")) {
    return false;
  }
  const bool quiet = body->quiet;
  body->quiet = true;
  const MsTy receiver = body_expr(body, member->u.member.left, MS_TY_NONE);
  body->quiet = quiet;
  return receiver != MS_TY_NONE && ms_ty_is(&body->program->types, receiver, MS_BUILTIN_Nullable);
}

MsTy body_lifted_function(Body *body, const MsExpr *value, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  uint32_t module = 0;
  const MsParams *ast = value->kind == MS_E_LAMBDA ? NULL : body_function_params(body, value, ty, &module);
  if (ast == NULL) {
    return ty;
  }
  MsTyParamList params = {0};
  bool lifted = false;
  for (size_t index = 0; index < ms_ty_param_count(types, ty); index++) {
    MsTyParam param = ms_ty_params(types, ty)[index];
    const bool missing_value = index == 0 && ms_ty_kind(types, param.ty) == MS_TY_TYPE &&
                               ms_span_is_text(ms_names_span(body->program->names, ms_ty_row(types, param.ty)->name), "Error") &&
                               is_ok_or_value(body, value);
    if (missing_value || (index < ast->len && body_param_omittable(body, ast->ptr[index]))) {
      param.flags |= MS_PARAM_LIFTED;
      lifted = true;
    }
    ms_ty_param_list_push(&params, param);
  }
  const MsTy result = lifted ? body_call_function_type(body, &params, ms_ty_result(types, ty), ms_ty_result_ref(types, ty)) : ty;
  ms_ty_param_list_free(&params);
  return result;
}

static MsTy body_call_signature(Body *body, MsPos pos, MsTy ty, bool *c_fn) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || !ms_ty_is(types, ty, MS_BUILTIN_CFn) || ms_ty_arg_count(types, ty) != 1) {
    return ty;
  }
  const MsTy signature = ms_ty_args(types, ty)[0];
  *c_fn = true;
  if (ms_ty_kind(types, signature) == MS_TY_FUNCTION) {
    body_check_c_signature(body, pos, "CFn", signature);
  }
  return signature;
}

static bool name_target(Body *body, const MsExpr *callee, MsTy expected, Target *target) {
  const MsLocal *local = body_find_local(body, callee->u.sym);
  if (local != NULL) {
    target->ref = body_local_ref(body, local);
    body_set_ref(body, callee->id, target->ref); /* a call of a function value reads the local */
    const MsTy shown = local->narrowed != MS_TY_NONE ? local->narrowed : local->ty;
    body_set_type(body, callee->id, shown);
    body_note_narrowing(body, callee, shown);
    target->sig = body_call_signature(body, callee->pos, shown, &target->c_fn);
    target->ast = local->fn_params;
    target->names = local->fn_names;
    target->ast_module = local->fn_module;
    return target->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, target->sig) == MS_TY_FUNCTION;
  }
  const MsSymbol *symbol = body_find_symbol(body, callee->u.sym);
  if (symbol == NULL && body->resolver.self != MS_TY_NONE &&
      ms_span_is_text(ms_names_span(body->program->names, callee->u.sym), "Self")) {
    /* `Self(...)` in a method builds the receiver's own type */
    const MsDef *home = body_def(body, body->resolver.self);
    symbol = home != NULL && ms_ty_kind(&body->program->types, body->resolver.self) == MS_TY_TYPE
                 ? &body->program->symbols.ptr[home->symbol]
                 : NULL;
  }
  if (symbol != NULL) {
    body_set_ref(body, callee->id, body_symbol_ref(body, symbol));
    if (symbol->kind == MS_SYMBOL_TYPE) {
      body_check_c_construct(body, callee->pos, symbol->ty);
    }
    return symbol_target(body, symbol, target);
  }
  MsTy owner = MS_TY_NONE;
  uint32_t index = 0;
  return body_find_case(body, callee->u.sym, expected, &callee->pos, &owner, &index) &&
         case_target(body, callee, callee->u.sym, owner, target);
}

/* Whether a call of `nargs` arguments fills the parameters of `match`. */
static bool fits_arguments(const Body *body, const MsMethodMatch *match, size_t nargs) {
  const size_t total = ms_ty_param_count(&body->program->types, match->ty);
  size_t required = 0;
  for (size_t at = 0; at < total; at++) {
    const MsTyParam *param = &ms_ty_params(&body->program->types, match->ty)[at];
    const MsParams *ast = match->entry != NULL ? &match->entry->source->func.params : NULL;
    if (ast == NULL && match->operation != NULL) {
      const MsMethod *declared = ms_check_operation_declaration(body->program, match->contract, match->operation);
      ast = declared == NULL ? NULL : &declared->func.params;
    }
    const bool defaulted = (param->flags & MS_PARAM_LIFTED) != 0 || (ast != NULL ? at < ast->len && body_param_omittable(body, ast->ptr[at])
                                                                       : ms_ty_is(&body->program->types, param->ty, MS_BUILTIN_Nullable));
    required += defaulted ? 0 : 1;
  }
  return nargs >= required && nargs <= total;
}

/* The match whose parameters a call of `nargs` arguments fills; the first when none does. */
static const MsMethodMatch *pick_overload(const Body *body, const MsMethodMatchList *found, size_t nargs) {
  for (size_t index = 0; index < found->len; index++) {
    if (fits_arguments(body, &found->ptr[index], nargs)) {
      return &found->ptr[index];
    }
  }
  return &found->ptr[0];
}

/* More than one implementation provides the member for this many arguments: reports it and answers true. */
static bool report_ambiguous(Body *body, const MsExpr *callee, MsTy receiver, const MsMethodMatchList *found,
                             size_t nargs) {
  size_t fitting = 0;
  for (size_t index = 0; index < found->len; index++) {
    fitting += fits_arguments(body, &found->ptr[index], nargs) ? 1 : 0;
  }
  if (fitting < 2 || body->quiet) {
    return fitting >= 2;
  }
  ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_RESOLUTION,
                   "ambiguous member %N on %T; more than one method provides it", callee->u.member.name, receiver);
  return true;
}

/* The method a member name calls: `m[key] = value` is `m.add(key, value)` and `xs[i] = value` is `xs.set(i, value)`. */
static MsName called_name(Body *body, const MsExpr *callee, MsTy receiver) {
  const MsSpan text = ms_names_span(body->program->names, callee->u.member.name);
  if (!ms_span_is_text(text, MS_INDEX_SET)) {
    return callee->u.member.name;
  }
  const bool map = ms_ty_is(&body->program->types, receiver, MS_BUILTIN_Map);
  return ms_names_intern(body->program->names, ms_span_of_text(map ? "add" : "set"));
}

/* A method of the receiver's type or an operation of its interface. */
static bool method_target(Body *body, const MsExpr *callee, MsTy receiver, Target *target) {
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, receiver, called_name(body, callee, receiver), &found);
  bool ok = found.len != 0;
  if (ok && report_ambiguous(body, callee, receiver, &found, target->nargs)) {
    ms_method_match_list_free(&found);
    body_set_ref(body, callee->id, target->ref);
    return false;
  }
  if (ok) {
    const MsMethodMatch *match = pick_overload(body, &found, target->nargs);
    target->sig = match->ty;
    target->receiver = callee->u.member.left;
    target->ref = body_method_ref(match, receiver);
    body_check_ptr_access(body, callee, receiver);
    if (match->entry != NULL) {
      target->ast = &match->entry->source->func.params;
      target->ast_module = match->entry->module;
      target->receiver_flags = (uint8_t)((match->entry->source->mutating ? MS_PARAM_VAR : 0) |
                                         (match->entry->source->consuming ? MS_PARAM_MOVE : 0));
      /* `ptr + 0` on a method with no variable list is undefined. Copy only when a tail remains. */
      const size_t shared = match->entry->shared;
      const size_t rest = match->entry->variables.len - shared;
      if (rest != 0) {
        copy_vars(target, match->entry->variables.ptr + shared, rest);
      }
      for (size_t at = 0; at < match->entry->shared && at < ms_ty_arg_count(&body->program->types, receiver); at++) {
        ms_ty_list_push(&target->outer_vars, match->entry->variables.ptr[at]);
        ms_ty_list_push(&target->outer_args, ms_ty_args(&body->program->types, receiver)[at]);
      }
    } else if (match->operation != NULL) {
      const MsMethod *declared = ms_check_operation_declaration(body->program, match->contract, match->operation);
      target->receiver_flags = declared == NULL ? 0 : (uint8_t)((declared->mutating ? MS_PARAM_VAR : 0) |
                                                                (declared->consuming ? MS_PARAM_MOVE : 0));
      copy_vars(target, match->operation->variables.ptr, match->operation->variables.len);
      const MsDef *home = match->contract != MS_TY_NONE ? body_def(body, match->contract) : NULL;
      for (size_t at = 0; home != NULL && at < home->variables.len && at < ms_ty_arg_count(&body->program->types, match->contract); at++) {
        ms_ty_list_push(&target->outer_vars, home->variables.ptr[at]);
        ms_ty_list_push(&target->outer_args, ms_ty_args(&body->program->types, match->contract)[at]);
      }
      if (declared != NULL) { /* the parameter names come from the declaration: shapes shared by operations carry one set */
        target->names = &declared->func.params;
        if (!match->native && home != NULL && home->symbol != 0) { /* an interface's own default is what an omitted argument takes */
          target->ast = &declared->func.params;
          target->ast_module = body->program->symbols.ptr[home->symbol].module;
        }
      }
    }
  }
  ms_method_match_list_free(&found);
  if (!ok) {
    body_report_unknown_member(body, callee, receiver);
  }
  body_set_ref(body, callee->id, target->ref);
  return ok;
}

static bool member_target(Body *body, const MsExpr *callee, Target *target) {
  const MsExpr *left = callee->u.member.left;
  /* `Type[Args].Case(...)`: the arguments are the type's explicit type arguments. */
  if (left->kind == MS_E_APPLY && left->u.apply.left->kind == MS_E_NAME && left->u.apply.types.len != 0 &&
      body_find_local(body, left->u.apply.left->u.sym) == NULL) {
    const MsSymbol *symbol = body_find_symbol(body, left->u.apply.left->u.sym);
    if (symbol != NULL && symbol->kind == MS_SYMBOL_TYPE) {
      body_resolve_type_args(body, left->u.apply.types.ptr, left->u.apply.types.len, &target->explicit_args);
      body_set_ref(body, left->u.apply.left->id, body_symbol_ref(body, symbol));
      body_set_ref(body, left->id, body_symbol_ref(body, symbol));
      body_set_type(body, left->id, symbol->ty);
      return !body_report_type_member(body, callee->pos, symbol->ty, callee->u.member.name, true) &&
             case_target(body, callee, callee->u.member.name, symbol->ty, target);
    }
  }
  if (left->kind == MS_E_NAME && body_find_local(body, left->u.sym) == NULL) {
    const MsSymbol *symbol = body_find_symbol(body, left->u.sym);
    if (symbol != NULL && symbol->kind == MS_SYMBOL_TYPE) {
      body_set_ref(body, left->id, body_symbol_ref(body, symbol));
      body_set_type(body, left->id, symbol->ty);
      return !body_report_type_member(body, callee->pos, symbol->ty, callee->u.member.name, true) &&
             case_target(body, callee, callee->u.member.name, symbol->ty, target);
    }
    if (symbol == NULL && body_report_primitive_member(body, left, callee->pos, callee->u.member.name, true)) {
      return false;
    }
  }
  const MsTy receiver = body_expr(body, left, MS_TY_NONE);
  MsTy field = MS_TY_NONE;
  uint32_t index = 0;
  if (body_field(body, receiver, callee->u.member.name, &field, &index)) {
    target->sig = field;
    target->ref = (MsRef){.kind = MS_REF_FIELD, .index = index, .owner = receiver};
    body_set_ref(body, callee->id, target->ref);
    return ms_ty_kind(&body->program->types, field) == MS_TY_FUNCTION;
  }
  return method_target(body, callee, receiver, target);
}

/* `f[T]` or `Type[T]` with explicit type arguments: the bracket reads as types, or as a value that names a
 * declared function or type rather than a local. */
static bool is_type_apply(Body *body, const MsExpr *callee) {
  if (callee->kind != MS_E_APPLY) {
    return false;
  }
  const MsExpr *left = callee->u.apply.left;
  if (callee->u.apply.value != NULL && left->kind == MS_E_MEMBER) {
    /* `xs.map[String](f)`: a method named with type arguments, not a field indexed by a value */
    const bool quiet = body->quiet;
    body->quiet = true;
    const MsTy receiver = body_expr(body, left->u.member.left, MS_TY_NONE);
    body->quiet = quiet;
    MsTy field = MS_TY_NONE;
    uint32_t at = 0;
    MsMethodMatchList found = {0};
    if (receiver != MS_TY_NONE && !body_field(body, receiver, left->u.member.name, &field, &at)) {
      ms_check_find_method(body->program, receiver, left->u.member.name, &found);
    }
    const bool method = found.len != 0;
    ms_method_match_list_free(&found);
    return method;
  }
  return callee->u.apply.value == NULL ||
         (left->kind == MS_E_NAME && body_find_local(body, left->u.sym) == NULL &&
          body_find_symbol(body, left->u.sym) != NULL);
}

bool body_resolve_target(Body *body, const MsExpr *callee, MsTy expected, Target *target) {
  if (is_type_apply(body, callee)) {
    body_resolve_type_args(body, callee->u.apply.types.ptr, callee->u.apply.types.len, &target->explicit_args);
    const bool ok = body_resolve_target(body, callee->u.apply.left, expected, target);
    body_set_type(body, callee->id, target->sig);
    return ok;
  }
  if (callee->kind == MS_E_NAME) {
    return name_target(body, callee, expected, target);
  }
  if (callee->kind == MS_E_MEMBER) {
    return member_target(body, callee, target);
  }
  target->sig = body_call_signature(body, callee->pos, body_expr(body, callee, MS_TY_NONE), &target->c_fn);
  target->ref = (MsRef){0};
  return target->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, target->sig) == MS_TY_FUNCTION;
}

/* A constructor or case call of an opaque type outside its module. */
void body_deny_opaque_build(Body *body, const MsExpr *call, const Target *target) {
  if (target->nominal == MS_TY_NONE) {
    return;
  }
  if (target->ref.kind != MS_REF_CASE) {
    (void)body_opaque_deniedf(body, call->pos, target->nominal, "it cannot be constructed here");
    return;
  }
  const MsExpr *callee = call->u.call.callee;
  const MsName name = callee->kind == MS_E_MEMBER ? callee->u.member.name : callee->u.sym;
  (void)body_opaque_deniedf(body, call->pos, target->nominal, "case %N cannot be built here", name);
}

/* ---- generic instantiation ---- */

void ms_instance_free(MsInstance *instance) {
  ms_ty_list_free(&instance->args);
  ms_ty_list_free(&instance->unbound);
  ms_string_release(&instance->message);
  *instance = (MsInstance){.message = ms_string_empty(), .conflict = SIZE_MAX};
}

static bool fail_instance(MsInstance *out, MsStrBuild *text) {
  out->message = ms_strbuild_finish(text);
  return false;
}

/* Matches `pattern` against `actual`, committing the bindings only when the whole match holds. */
static bool unify_commit(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count,
                         MsTy *bound) {
  MsTyList trial = {0};
  for (size_t index = 0; index < count; index++) {
    ms_ty_list_push(&trial, bound[index]);
  }
  const bool ok = ms_check_unify(types, pattern, actual, vars, count, trial.ptr);
  for (size_t index = 0; ok && index < count; index++) {
    bound[index] = trial.ptr[index];
  }
  ms_ty_list_free(&trial);
  return ok;
}

/* An argument for a nullable parameter may be the payload itself. */
static bool unify_argument(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count,
                           MsTy *bound) {
  if (unify_commit(types, pattern, actual, vars, count, bound)) {
    return true;
  }
  /* A variable another argument bound to `U?` takes a `U` (it converts), and one bound to `U` widens to `U?`. */
  for (size_t index = 0; index < count; index++) {
    if (vars[index] != pattern || bound[index] == MS_TY_NONE) {
      continue;
    }
    if (ms_ty_is(types, bound[index], MS_BUILTIN_Nullable) && ms_ty_arg_count(types, bound[index]) == 1 &&
        ms_ty_args(types, bound[index])[0] == actual) {
      return true;
    }
    if (ms_ty_is(types, actual, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, actual) == 1 &&
        ms_ty_args(types, actual)[0] == bound[index]) {
      bound[index] = actual;
      return true;
    }
  }
  return ms_ty_is(types, pattern, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, pattern) == 1 &&
         unify_commit(types, ms_ty_args(types, pattern)[0], actual, vars, count, bound);
}

/* Whether `actual` fits `pattern` where a part that failed to resolve (invalid) fits anything. */
static bool unify_tolerant(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count,
                           MsTy *bound) {
  if (ms_ty_is_invalid(types, actual) || ms_ty_is_invalid(types, pattern)) {
    return true;
  }
  for (size_t index = 0; index < count; index++) {
    if (vars[index] != pattern) {
      continue;
    }
    if (bound[index] == MS_TY_NONE) {
      bound[index] = actual;
      return true;
    }
    return bound[index] == actual || ms_ty_is_invalid(types, bound[index]);
  }
  if (!ms_ty_has_variable(types, pattern)) {
    return pattern == actual;
  }
  const MsTyRow *want = ms_ty_row(types, pattern);
  const MsTyRow *have = ms_ty_row(types, actual);
  if (want->id != have->id || want->kind != have->kind || want->arg_count != have->arg_count ||
      want->param_count != have->param_count) {
    return false;
  }
  for (uint32_t index = 0; index < want->arg_count; index++) {
    if (!unify_tolerant(types, ms_ty_args(types, pattern)[index], ms_ty_args(types, actual)[index], vars, count, bound)) {
      return false;
    }
  }
  for (uint32_t index = 0; index < want->param_count; index++) {
    if (!unify_tolerant(types, ms_ty_params(types, pattern)[index].ty, ms_ty_params(types, actual)[index].ty, vars,
                        count, bound)) {
      return false;
    }
  }
  return want->kind != MS_TY_FUNCTION || want->result == MS_TY_NONE || have->result == MS_TY_NONE ||
         unify_tolerant(types, want->result, have->result, vars, count, bound);
}

static void conflict(MsInstance *out, size_t param, const MsTy *bound, size_t count) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "conflicting generic inference; arguments imply different types for one type "
                                 "parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)");
  (void)fail_instance(out, &text);
  out->conflict = param;
  for (size_t index = 0; index < count; index++) {
    ms_ty_list_push(&out->args, bound[index]);
  }
}

/* The default of each unbound variable, read with the bindings known so far. */
static void apply_defaults(MsCheckProgram *program, const MsTy *vars, size_t count, MsTy *bound) {
  for (size_t index = 0; index < count; index++) {
    const MsTyVariable *record = ms_ty_variable(&program->types, vars[index]);
    if (bound[index] != MS_TY_NONE || record == NULL || record->default_ty == MS_TY_NONE) {
      continue;
    }
    MsTyList known_vars = {0};
    MsTyList known_args = {0};
    for (size_t at = 0; at < count; at++) {
      if (bound[at] != MS_TY_NONE) {
        ms_ty_list_push(&known_vars, vars[at]);
        ms_ty_list_push(&known_args, bound[at]);
      }
    }
    bound[index] = ms_ty_subst(&program->types, record->default_ty, known_vars.ptr, known_args.ptr, known_vars.len);
    ms_ty_list_free(&known_vars);
    ms_ty_list_free(&known_args);
  }
}

void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound,
                              MsInstance *out) {
  const MsTyTable *types = &program->types;
  MsStrBuild list = ms_strbuild_new();
  MsStrBuild parts = ms_strbuild_new();
  size_t missing = 0;
  for (size_t index = 0; index < count; index++) {
    const MsSpan variable = ms_names_span(program->names, ms_ty_row(types, vars[index])->name);
    if (index > 0) {
      ms_strbuild_append_text(&parts, ", ");
    }
    if (bound[index] != MS_TY_NONE) {
      ms_ty_show(&parts, program->names, types, bound[index]);
      continue;
    }
    ms_strbuild_append(&parts, variable);
    ms_ty_list_push(&out->unbound, vars[index]);
    if (missing++ > 0) {
      ms_strbuild_append_text(&list, ", ");
    }
    ms_strbuild_append(&list, variable);
  }
  for (size_t index = 0; index < count; index++) { /* what was fixed, for a result that keeps it */
    ms_ty_list_push(&out->args, bound[index]);
  }
  MsStrBuild text = ms_strbuild_new();
  const char *noun = missing == 1 ? "argument" : "arguments";
  const char *each = missing == 1 ? "an explicit type for" : "explicit types for";
  ms_check_appendf(program, &text,
                   "cannot infer type %s %S for %S; write %S[%S](...) with %s %S; call "
                   "arguments and the expected result must determine every type parameter",
                   noun, ms_strbuild_span(&list), name, name, ms_strbuild_span(&parts), each, ms_strbuild_span(&list));
  ms_strbuild_free(&list);
  ms_strbuild_free(&parts);
  (void)fail_instance(out, &text);
}

static bool is_own(const MsTy *variables, size_t count, MsTy ty) {
  for (size_t index = 0; index < count; index++) {
    if (variables[index] == ty) {
      return true;
    }
  }
  return false;
}

static bool infer(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars, MsSpan name,
                  const MsTy *explicit_args, size_t nexplicit, const MsTy *arg_tys, size_t nargs,
                  const size_t *order, MsTy expected_result, MsInstance *out, MsTy *bound) {
  MsTyTable *types = &program->types;
  *out = (MsInstance){.ty = callee, .message = ms_string_empty(), .conflict = SIZE_MAX};
  if (nexplicit > nvars) {
    MsStrBuild text = ms_strbuild_new();
    if (nvars == 0) {
      ms_check_appendf(program, &text, "nongeneric function cannot take type arguments; remove the [...] after %S", name);
    } else {
      ms_check_appendf(program, &text, "generic arity mismatch; expected %zu type arguments, found %zu", nvars, nexplicit);
    }
    return fail_instance(out, &text);
  }
  for (size_t index = 0; index < nexplicit; index++) {
    bound[index] = ms_ty_is_invalid(types, explicit_args[index]) ? MS_TY_NONE : explicit_args[index];
  }
  const size_t nparams = ms_ty_param_count(types, callee);
  for (size_t position = 0; position < nargs && position < nparams && nvars > 0; position++) {
    const size_t index = order != NULL ? order[position] : position;
    const MsTy pattern = ms_ty_params(types, callee)[index].ty;
    const MsTy actual = arg_tys[index];
    if (actual == MS_TY_NONE || ms_ty_is_invalid(types, actual) || !ms_ty_has_variable(types, pattern)) {
      continue;
    }
    if (unify_argument(types, pattern, actual, variables, nvars, bound)) {
      continue;
    }
    MsTyList fresh = {0};
    for (size_t at = 0; at < nvars; at++) {
      ms_ty_list_push(&fresh, MS_TY_NONE);
    }
    bool alone = unify_argument(types, pattern, actual, variables, nvars, fresh.ptr);
    if (!alone && ms_ty_kind(types, actual) == MS_TY_FUNCTION && holds_invalid(types, actual, 6)) { /* a callback with an unresolved slot conflicts where its resolved parts do not fit */
      for (size_t at = 0; at < nvars; at++) {
        fresh.ptr[at] = MS_TY_NONE;
      }
      alone = !unify_tolerant(types, pattern, actual, variables, nvars, fresh.ptr);
    }
    ms_ty_list_free(&fresh);
    if (alone) {
      conflict(out, index, bound, nvars);
      return false;
    }
  }
  const MsTy result = ms_ty_result(types, callee);
  if (expected_result != MS_TY_NONE && ms_ty_is(types, expected_result, MS_BUILTIN_Nullable) &&
      ms_ty_arg_count(types, expected_result) == 1 && ms_ty_kind(types, result) != MS_TY_VARIABLE &&
      !ms_ty_is(types, result, MS_BUILTIN_Nullable)) {
    expected_result = ms_ty_args(types, expected_result)[0]; /* a value converts to the optional that is expected */
  }
  MsTyList from_arguments = {0}; /* what the arguments bound, before the expected result is consulted */
  for (size_t at = 0; at < nvars; at++) {
    ms_ty_list_push(&from_arguments, bound[at]);
  }
  if (expected_result != MS_TY_NONE && !ms_ty_is_invalid(types, expected_result) && nvars > 0 &&
      ms_ty_has_variable(types, result)) {
    if (!unify_commit(types, result, expected_result, variables, nvars, bound)) {
      /* Arguments already fixed one part of the result; the expected type still decides the parts they did not. */
      const size_t parts = ms_ty_arg_count(types, result);
      for (size_t part = 0; ms_ty_row(types, result)->id == ms_ty_row(types, expected_result)->id &&
                            parts == ms_ty_arg_count(types, expected_result) && part < parts;
           part++) {
        const MsTy pattern = ms_ty_args(types, result)[part];
        const MsTy wanted = ms_ty_args(types, expected_result)[part];
        for (size_t at = 0; at < nvars; at++) {
          /* An argument typed T where T? is expected converts, so the expected type wins. */
          if (variables[at] == pattern && bound[at] != MS_TY_NONE && ms_ty_is(types, wanted, MS_BUILTIN_Nullable) &&
              ms_ty_arg_count(types, wanted) == 1 && ms_ty_args(types, wanted)[0] == bound[at]) {
            bound[at] = wanted;
          }
          /* An argument that implements the expected interface converts to it, so the expected type wins. */
          if (variables[at] == pattern && bound[at] != MS_TY_NONE && ms_ty_kind(types, wanted) == MS_TY_CONTRACT &&
              ms_ty_kind(types, bound[at]) != MS_TY_CONTRACT && ms_check_implements(program, bound[at], wanted)) {
            bound[at] = wanted;
          }
        }
        (void)unify_commit(types, pattern, wanted, variables, nvars, bound);
      }
    }
  }
  for (size_t at = 0; at < nvars; at++) {
    /* An open variable of another call, offered only by the expected result, loses to the variable's own default. */
    const MsTyVariable *record = ms_ty_variable(types, variables[at]);
    if (from_arguments.ptr[at] == MS_TY_NONE && bound[at] != MS_TY_NONE && record != NULL &&
        record->default_ty != MS_TY_NONE && ms_ty_kind(types, bound[at]) == MS_TY_VARIABLE &&
        !is_own(variables, nvars, bound[at])) {
      bound[at] = MS_TY_NONE;
    }
  }
  ms_ty_list_free(&from_arguments);
  apply_defaults(program, variables, nvars, bound);
  for (size_t index = 0; index < nvars; index++) {
    if (bound[index] == MS_TY_NONE) {
      ms_check_missing_message(program, name, variables, nvars, bound, out);
      return false;
    }
  }
  for (size_t index = 0; index < nvars; index++) {
    MsString why = ms_string_empty();
    if (!ms_check_bounds_hold_with(program, variables[index], bound[index], variables, bound, nvars,
                                  index < nexplicit ? "use a type that implements it" : "pass a type that already implements it", &why)) {
      out->message = why;
      return false;
    }
  }
  for (size_t index = 0; index < nvars; index++) {
    ms_ty_list_push(&out->args, bound[index]);
  }
  out->ty = ms_ty_subst(types, callee, variables, bound, nvars);
  return true;
}

bool ms_check_instantiate(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars, MsSpan name,
                          const MsTy *explicit_args, size_t nexplicit, const MsTy *arg_tys, size_t nargs,
                          const size_t *order, MsTy expected_result, MsInstance *out) {
  MsTyList bound = {0};
  for (size_t index = 0; index < nvars; index++) {
    ms_ty_list_push(&bound, MS_TY_NONE);
  }
  const bool ok = infer(program, callee, variables, nvars, name, explicit_args, nexplicit, arg_tys, nargs,
                        order, expected_result, out, bound.ptr);
  ms_ty_list_free(&bound);
  return ok;
}
