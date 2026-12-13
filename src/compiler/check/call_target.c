/* compiler/check/call_target.c: resolving call targets and generic instantiation. */
#include "compiler/check/body.h"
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

MsTy body_call_function_type(Body *body, const MsTyParamList *params, MsTy result, bool result_ref) {
  return ms_ty_function(&body->program->types, body->program->names, params->ptr, (uint32_t)params->len, result, result_ref);
}

static void copy_vars(Target *target, const MsTy *vars, size_t count) {
  for (size_t i = 0; i < count; i++) ms_ty_list_push(&target->vars, vars[i]);
}

static void constructor_target(Body *body, Target *target, MsTy owner, const MsTyParamList *fields) {
  target->constructor = true;
  target->nominal = owner;
  target->sig = body_call_function_type(body, fields, owner, false);
  const MsDef *def = body_def(body, owner);
  if (def != NULL) copy_vars(target, def->variables.ptr, def->variables.len);
}

static bool symbol_target(Body *body, const MsSymbol *sym, Target *target) {
  target->ref = body_symbol_ref(body, sym);
  if (sym->kind == MS_SYMBOL_TYPE) {
    const MsDef *def = body_def(body, sym->ty);
    const MsTyKind kind = ms_ty_kind(&body->program->types, sym->ty);
    if (def != NULL && kind == MS_TY_CONTRACT) target->nominal = sym->ty;
    if (def == NULL || (kind != MS_TY_TYPE && kind != MS_TY_NATIVE)) return false;
    MsTyParamList values = {0};
    if (kind == MS_TY_NATIVE && ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Set) && def->variables.len == 1) {
      ms_ty_param_list_push(&values, (MsTyParam){.name = ms_names_intern(body->program->names, ms_span_of_text("values")),
                                                 .ty = body_std_type(body, "List", def->variables.ptr, 1), .flags = MS_PARAM_LIFTED});
    }
    constructor_target(body, target, sym->ty, values.len != 0 ? &values : &def->fields);
    ms_ty_param_list_free(&values);
    target->builtin = kind == MS_TY_NATIVE;
    if (sym->decl != NULL && sym->decl->kind == MS_D_TYPE) {
      target->ast = &sym->decl->u.type.fields;
      target->ast_module = sym->module;
    }
    return true;
  }
  if (sym->ty == MS_TY_NONE || ms_ty_kind(&body->program->types, sym->ty) != MS_TY_FUNCTION) return false;
  target->sig = sym->ty;
  const MsSpan written = ms_names_span(body->program->names, sym->name);
  target->constructor = !ms_check_is_user_module(body->program, sym->module) &&
                        (ms_span_is_text(written, "ok") || ms_span_is_text(written, "error") || ms_span_is_text(written, "some"));
  copy_vars(target, body->program->symbol_vars.ptr + sym->var_at, sym->var_count);
  if (sym->decl != NULL && sym->decl->kind == MS_D_FN) {
    target->ast = &sym->decl->u.fn.params;
    target->ast_module = sym->module;
  }
  return true;
}

static bool case_target(Body *body, const MsExpr *callee, MsName name, MsTy owner, Target *target) {
  uint32_t index = 0;
  const MsTyCase *kase = body_case_of(body, owner, name, &index);
  if (kase == NULL) { body_report_unknown_case(body, callee->pos, name, owner, true); return false; }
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

static const MsParams *member_fn_params(Body *body, const MsExpr *value, MsTy ty, bool names_only, uint32_t *module) {
  if (value->kind == MS_E_APPLY) return member_fn_params(body, value->u.apply.left, MS_TY_NONE, names_only, module);
  if (value->kind != MS_E_MEMBER) return NULL;
  const MsSymbol *ns_sym = NULL;
  if (body_find_namespace_member(body, value->u.member.left, value->u.member.name, value->pos, false, &ns_sym)) {
    if (ns_sym == NULL || ns_sym->decl == NULL || ns_sym->decl->kind != MS_D_FN || (ty != MS_TY_NONE && ty != ns_sym->ty)) return NULL;
    if (module != NULL) *module = ns_sym->module;
    return &ns_sym->decl->u.fn.params;
  }
  const bool quiet = body->quiet;
  body->quiet = true;
  const MsTy receiver = body_expr(body, value->u.member.left, MS_TY_NONE);
  body->quiet = quiet;
  MsMethodMatchList found = {0};
  const MsParams *ast = NULL;
  if (receiver != MS_TY_NONE) ms_check_find_method(body->program, receiver, value->u.member.name, &found);
  const MsTy bound_ty = found.len == 1 ? body_bound_method_type(body, &found.ptr[0], receiver) : MS_TY_NONE;
  if (found.len == 1 && (ty == MS_TY_NONE || bound_ty == ty)) {
    if (!names_only && found.ptr[0].entry != NULL) {
      ast = &found.ptr[0].entry->source->func.params;
      if (module != NULL) *module = found.ptr[0].entry->module;
    } else if (found.ptr[0].entry == NULL && found.ptr[0].operation != NULL && (names_only || !found.ptr[0].native)) {
      const MsMethod *declared = ms_check_operation_declaration(body->program, found.ptr[0].contract, found.ptr[0].operation);
      const MsDef *home = found.ptr[0].contract != MS_TY_NONE ? body_def(body, found.ptr[0].contract) : NULL;
      if (declared != NULL && (names_only || (home != NULL && home->symbol != 0))) {
        ast = &declared->func.params;
        if (module != NULL && home != NULL && home->symbol != 0) *module = body->program->symbols.ptr[home->symbol].module;
      }
    }
  }
  ms_method_match_list_free(&found);
  return ast;
}

const MsParams *body_function_params(Body *body, const MsExpr *value, MsTy ty, uint32_t *module) {
  *module = body->module;
  if (ty == MS_TY_NONE || ms_ty_kind(&body->program->types, ty) != MS_TY_FUNCTION) return NULL;
  const MsTy check = value->kind == MS_E_APPLY ? MS_TY_NONE : ty;
  while (value->kind == MS_E_APPLY) value = value->u.apply.left;
  if (value->kind == MS_E_MEMBER) return member_fn_params(body, value, check, false, module);
  if (value->kind == MS_E_LAMBDA) return &value->u.lambda.params;
  const MsSymbol *sym = value->kind == MS_E_NAME && body_find_local(body, value->u.sym) == NULL
                            ? body_find_symbol(body, value->u.sym) : NULL;
  if (sym == NULL || sym->decl == NULL || sym->decl->kind != MS_D_FN || (check != MS_TY_NONE && check != sym->ty)) return NULL;
  *module = sym->module;
  return &sym->decl->u.fn.params;
}

const MsParams *body_function_names(Body *body, const MsExpr *value, MsTy ty) {
  return member_fn_params(body, value, ty, true, NULL);
}

static bool is_ok_or_value(Body *body, const MsExpr *value) {
  const MsExpr *m = value->kind == MS_E_APPLY ? value->u.apply.left : value;
  if (m->kind != MS_E_MEMBER || !ms_span_is_text(ms_names_span(body->program->names, m->u.member.name), "ok_or")) return false;
  const bool quiet = body->quiet;
  body->quiet = true;
  const MsTy receiver = body_expr(body, m->u.member.left, MS_TY_NONE);
  body->quiet = quiet;
  return receiver != MS_TY_NONE && ms_ty_is(&body->program->types, receiver, MS_BUILTIN_Nullable);
}

MsTy body_lifted_function(Body *body, const MsExpr *value, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  uint32_t module = 0;
  const MsParams *ast = value->kind == MS_E_LAMBDA ? NULL : body_function_params(body, value, ty, &module);
  if (ast == NULL) return ty;
  MsTyParamList params = {0};
  bool lifted = false;
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) {
    MsTyParam p = ms_ty_params(types, ty)[i];
    const bool miss = i == 0 && ms_ty_kind(types, p.ty) == MS_TY_TYPE &&
                      ms_span_is_text(ms_names_span(body->program->names, ms_ty_row(types, p.ty)->name), "Error") &&
                      is_ok_or_value(body, value);
    if (miss || (i < ast->len && body_param_omittable(body, ast->ptr[i]))) { p.flags |= MS_PARAM_LIFTED; lifted = true; }
    ms_ty_param_list_push(&params, p);
  }
  const MsTy result = lifted ? body_call_function_type(body, &params, ms_ty_result(types, ty), ms_ty_result_ref(types, ty)) : ty;
  ms_ty_param_list_free(&params);
  return result;
}

static MsTy body_call_signature(Body *body, MsPos pos, MsTy ty, bool *c_fn) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || !ms_ty_is(types, ty, MS_BUILTIN_CFn) || ms_ty_arg_count(types, ty) != 1) return ty;
  const MsTy sig = ms_ty_args(types, ty)[0];
  *c_fn = true;
  if (ms_ty_kind(types, sig) == MS_TY_FUNCTION) body_check_c_signature(body, pos, "CFn", sig);
  return sig;
}

static bool name_target(Body *body, const MsExpr *callee, MsTy expected, Target *target) {
  const MsLocal *local = body_find_local(body, callee->u.sym);
  if (local != NULL) {
    target->ref = body_local_ref(body, local);
    body_set_ref(body, callee->id, target->ref);
    const MsTy shown = local->narrowed != MS_TY_NONE ? local->narrowed : local->ty;
    body_set_type(body, callee->id, shown);
    body_note_narrowing(body, callee, shown);
    target->sig = body_call_signature(body, callee->pos, shown, &target->c_fn);
    target->ast = local->fn_params;
    target->names = local->fn_names;
    target->ast_module = local->fn_module;
    return target->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, target->sig) == MS_TY_FUNCTION;
  }
  const MsSymbol *sym = body_find_symbol(body, callee->u.sym);
  if (sym == NULL && body->resolver.self != MS_TY_NONE &&
      ms_span_is_text(ms_names_span(body->program->names, callee->u.sym), "Self")) {
    const MsDef *home = body_def(body, body->resolver.self);
    sym = home != NULL && ms_ty_kind(&body->program->types, body->resolver.self) == MS_TY_TYPE
              ? &body->program->symbols.ptr[home->symbol] : NULL;
  }
  if (sym != NULL) {
    body_set_ref(body, callee->id, body_symbol_ref(body, sym));
    if (sym->kind == MS_SYMBOL_TYPE) body_check_c_construct(body, callee->pos, sym->ty);
    return symbol_target(body, sym, target);
  }
  MsTy owner = MS_TY_NONE;
  uint32_t index = 0;
  if (body_find_case(body, callee->u.sym, expected, &callee->pos, &owner, &index)) return case_target(body, callee, callee->u.sym, owner, target);
  body_report_unknown_binding(body, callee->pos, callee->u.sym, true);
  return false;
}

static bool fits_arguments(const Body *body, const MsMethodMatch *match, size_t nargs) {
  const size_t total = ms_ty_param_count(&body->program->types, match->ty);
  size_t required = 0;
  for (size_t at = 0; at < total; at++) {
    const MsTyParam *p = &ms_ty_params(&body->program->types, match->ty)[at];
    const MsParams *ast = match->entry != NULL ? &match->entry->source->func.params : NULL;
    if (ast == NULL && match->operation != NULL) {
      const MsMethod *declared = ms_check_operation_declaration(body->program, match->contract, match->operation);
      ast = declared == NULL ? NULL : &declared->func.params;
    }
    const bool def = (p->flags & MS_PARAM_LIFTED) != 0 ||
                     (ast != NULL ? at < ast->len && body_param_omittable(body, ast->ptr[at])
                                  : ms_ty_is(&body->program->types, p->ty, MS_BUILTIN_Nullable));
    required += def ? 0 : 1;
  }
  return nargs >= required && nargs <= total;
}

static bool method_target(Body *body, const MsExpr *callee, MsTy receiver, Target *target) {
  MsMethodMatchList found = {0};
  const MsSpan text = ms_names_span(body->program->names, callee->u.member.name);
  const MsName called = ms_span_is_text(text, MS_INDEX_SET)
                            ? ms_names_intern(body->program->names, ms_span_of_text(ms_ty_is(&body->program->types, receiver, MS_BUILTIN_Map) ? "add" : "set"))
                            : callee->u.member.name;
  ms_check_find_method(body->program, receiver, called, &found);
  size_t fitting = 0;
  const MsMethodMatch *match = found.len != 0 ? &found.ptr[0] : NULL;
  for (size_t i = 0; i < found.len; i++) {
    if (fits_arguments(body, &found.ptr[i], target->nargs)) {
      if (fitting == 0) match = &found.ptr[i];
      fitting++;
    }
  }
  if (found.len != 0 && fitting >= 2) {
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_RESOLUTION,
                       "ambiguous member %N on %T; more than one method provides it", callee->u.member.name, receiver);
    }
    ms_method_match_list_free(&found);
    body_set_ref(body, callee->id, target->ref);
    return false;
  }
  const bool ok = found.len != 0;
  if (ok) {
    target->sig = match->ty;
    target->receiver = callee->u.member.left;
    target->ref = body_method_ref(match, receiver);
    body_check_ptr_access(body, callee, receiver);
    if (match->entry != NULL) {
      target->ast = &match->entry->source->func.params;
      target->ast_module = match->entry->module;
      target->receiver_flags = (uint8_t)((match->entry->source->mutating ? MS_PARAM_VAR : 0) |
                                         (match->entry->source->consuming ? MS_PARAM_MOVE : 0));
      const size_t shared = match->entry->shared, rest = match->entry->variables.len - shared;
      if (rest != 0) copy_vars(target, match->entry->variables.ptr + shared, rest);
      for (size_t at = 0; at < shared && at < ms_ty_arg_count(&body->program->types, receiver); at++) {
        ms_ty_list_push(&target->outer_vars, match->entry->variables.ptr[at]);
        ms_ty_list_push(&target->outer_args, ms_ty_args(&body->program->types, receiver)[at]);
      }
    } else if (match->operation != NULL) {
      const MsMethod *declared = ms_check_operation_declaration(body->program, match->contract, match->operation);
      target->receiver_flags = declared == NULL ? 0
                               : (uint8_t)((declared->mutating ? MS_PARAM_VAR : 0) | (declared->consuming ? MS_PARAM_MOVE : 0));
      copy_vars(target, match->operation->variables.ptr, match->operation->variables.len);
      const MsDef *home = match->contract != MS_TY_NONE ? body_def(body, match->contract) : NULL;
      for (size_t at = 0; home != NULL && at < home->variables.len && at < ms_ty_arg_count(&body->program->types, match->contract); at++) {
        ms_ty_list_push(&target->outer_vars, home->variables.ptr[at]);
        ms_ty_list_push(&target->outer_args, ms_ty_args(&body->program->types, match->contract)[at]);
      }
      if (declared != NULL) {
        target->names = &declared->func.params;
        if (!match->native && home != NULL && home->symbol != 0) {
          target->ast = &declared->func.params;
          target->ast_module = body->program->symbols.ptr[home->symbol].module;
        }
      }
    }
  }
  ms_method_match_list_free(&found);
  if (!ok) body_report_unknown_member(body, callee, receiver);
  body_set_ref(body, callee->id, target->ref);
  return ok;
}

static bool plain_literal(const MsExpr *expr) {
  if (expr->kind == MS_E_NUMBER || (expr->kind == MS_E_UNARY && expr->op == MS_U_NEG)) {
    return (expr->kind == MS_E_NUMBER ? expr : expr->u.bin.left)->kind == MS_E_NUMBER;
  }
  for (uint32_t i = 0; expr->kind == MS_E_LIST && i < expr->u.list.len; i++) {
    if (!plain_literal(expr->u.list.ptr[i])) return false;
  }
  return expr->kind == MS_E_LIST;
}

/* The receiver's type. A literal receiver takes the type the call's result needs when the method returns its
 * receiver's own type, so `var zeros List[UInt8] = [0].repeated(n)` reads `[0]` as `var row List[UInt8] = [0]` does. */
static MsTy receiver_type(Body *body, const MsExpr *callee, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  const MsExpr *left = callee->u.member.left;
  if (expected == MS_TY_NONE || !plain_literal(left)) return body_expr(body, left, MS_TY_NONE);
  expected = ms_ty_unref(types, expected);
  const MsTy inner = ms_ty_unwrap_nullable(types, expected);
  if (inner != MS_TY_NONE) expected = inner;
  MsMethodMatchList found = {0};
  if (!ms_ty_is_invalid(types, expected)) ms_check_find_method(body->program, expected, callee->u.member.name, &found);
  bool adopts = found.len == 1 && ms_ty_result(types, found.ptr[0].ty) == expected;
  ms_method_match_list_free(&found);
  if (adopts) {
    const bool quiet = body->quiet;
    body->quiet = true;
    adopts = body_expr(body, left, expected) == expected;
    body->quiet = quiet;
  }
  return body_expr(body, left, adopts ? expected : MS_TY_NONE);
}

static bool member_target(Body *body, const MsExpr *callee, MsTy expected, Target *target) {
  const MsExpr *left = callee->u.member.left;
  const MsSymbol *ns_sym = NULL;
  if (body_find_namespace_member(body, left, callee->u.member.name, callee->pos, true, &ns_sym)) {
    if (ns_sym == NULL) return false;
    body_set_ref(body, callee->id, body_symbol_ref(body, ns_sym));
    if (ns_sym->kind == MS_SYMBOL_TYPE) body_check_c_construct(body, callee->pos, ns_sym->ty);
    return symbol_target(body, ns_sym, target);
  }
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) &&
                       left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left;
  const MsSymbol *sym = NULL;
  bool from_ns = false;
  if (named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL) {
    sym = body_find_symbol(body, named->u.sym);
  } else if (named->kind == MS_E_MEMBER) {
    from_ns = body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &sym);
  }
  if (sym != NULL && sym->kind == MS_SYMBOL_TYPE) {
    if (ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Result) && body_report_type_member(body, callee->pos, sym->ty, callee->u.member.name, true)) return false;
    if (applied) {
      body_set_ref(body, named->id, body_symbol_ref(body, sym));
      if (!body_resolve_head_args(body, left, sym, &target->explicit_args)) return false;
    }
    body_set_ref(body, left->id, body_symbol_ref(body, sym));
    body_set_type(body, left->id, sym->ty);
    return !body_report_type_member(body, callee->pos, sym->ty, callee->u.member.name, true) &&
           case_target(body, callee, callee->u.member.name, sym->ty, target);
  }
  if (!applied && !from_ns && named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL && sym == NULL &&
      body_report_primitive_member(body, left, callee->pos, callee->u.member.name, true)) return false;
  const MsTy receiver = receiver_type(body, callee, expected);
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

static bool is_type_apply(Body *body, const MsExpr *callee) {
  if (callee->kind != MS_E_APPLY) return false;
  const MsExpr *left = callee->u.apply.left;
  if (callee->u.apply.value != NULL && left->kind == MS_E_MEMBER) {
    const MsSymbol *ns_sym = NULL;
    if (body_find_namespace_member(body, left->u.member.left, left->u.member.name, left->pos, false, &ns_sym)) {
      return ns_sym != NULL;
    }
    const bool quiet = body->quiet;
    body->quiet = true;
    const MsTy recv = body_expr(body, left->u.member.left, MS_TY_NONE);
    body->quiet = quiet;
    MsTy field = MS_TY_NONE;
    uint32_t at = 0;
    MsMethodMatchList found = {0};
    if (recv != MS_TY_NONE && !body_field(body, recv, left->u.member.name, &field, &at)) {
      ms_check_find_method(body->program, recv, left->u.member.name, &found);
    }
    const bool method = found.len != 0;
    ms_method_match_list_free(&found);
    return method;
  }
  return callee->u.apply.value == NULL ||
         (left->kind == MS_E_NAME && body_find_local(body, left->u.sym) == NULL && body_find_symbol(body, left->u.sym) != NULL);
}

bool body_resolve_target(Body *body, const MsExpr *callee, MsTy expected, Target *target) {
  if (is_type_apply(body, callee)) {
    body_resolve_type_args(body, callee->u.apply.types.ptr, callee->u.apply.types.len, &target->explicit_args);
    const bool ok = body_resolve_target(body, callee->u.apply.left, expected, target);
    body_set_type(body, callee->id, target->sig);
    return ok;
  }
  if (callee->kind == MS_E_NAME) return name_target(body, callee, expected, target);
  if (callee->kind == MS_E_MEMBER) return member_target(body, callee, expected, target);
  target->sig = body_call_signature(body, callee->pos, body_expr(body, callee, MS_TY_NONE), &target->c_fn);
  target->ref = (MsRef){0};
  return target->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, target->sig) == MS_TY_FUNCTION;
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

/* ---- generic instantiation ---- */

void ms_instance_free(MsInstance *instance) {
  ms_ty_list_free(&instance->args);
  ms_ty_list_free(&instance->unbound);
  ms_string_release(&instance->message);
  *instance = (MsInstance){.message = ms_string_empty(), .conflict = SIZE_MAX};
}

static bool fail_instance(MsInstance *out, MsCode code, MsStrBuild *text) {
  out->message = ms_strbuild_finish(text);
  out->code = code;
  return false;
}

static bool unify_commit(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound) {
  MsTyList trial = {0};
  for (size_t i = 0; i < count; i++) ms_ty_list_push(&trial, bound[i]);
  const bool ok = ms_check_unify(types, pattern, actual, vars, count, trial.ptr);
  for (size_t i = 0; ok && i < count; i++) bound[i] = trial.ptr[i];
  ms_ty_list_free(&trial);
  return ok;
}

static bool unify_argument(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound) {
  if (unify_commit(types, pattern, actual, vars, count, bound)) return true;
  const MsTy inner = ms_ty_unwrap_nullable(types, pattern);
  return inner != MS_TY_NONE && unify_commit(types, inner, actual, vars, count, bound);
}

void ms_check_missing_message(MsCheckProgram *program, MsSpan name, const MsTy *vars, size_t count, const MsTy *bound,
                              MsInstance *out) {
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
  ms_strbuild_free(&list);
  ms_strbuild_free(&parts);
  (void)fail_instance(out, MS_CODE(3080, 1), &text);
}

static bool is_own(const MsTy *vars, size_t count, MsTy ty) {
  for (size_t i = 0; i < count; i++) if (vars[i] == ty) return true;
  return false;
}

static bool infer(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars, MsSpan name,
                  const MsTy *explicit_args, size_t nexplicit, const MsTy *arg_tys, size_t nargs,
                  const size_t *order, MsTy expected_result, MsInstance *out, MsTy *bound) {
  MsTyTable *types = &program->types;
  *out = (MsInstance){.ty = callee, .message = ms_string_empty(), .conflict = SIZE_MAX};
  if (nexplicit > nvars) {
    MsStrBuild text = ms_strbuild_new();
    if (nvars == 0) ms_check_appendf(program, &text, "nongeneric function cannot take type arguments; remove the [...] after %S", name);
    else ms_check_appendf(program, &text, "generic arity mismatch; expected %zu type arguments, found %zu", nvars, nexplicit);
    return fail_instance(out, nvars == 0 ? MS_CHECK_TYPE : MS_CODE(3080, 0), &text);
  }
  for (size_t i = 0; i < nexplicit; i++) bound[i] = ms_ty_is_invalid(types, explicit_args[i]) ? MS_TY_NONE : explicit_args[i];
  const size_t nparams = ms_ty_param_count(types, callee);
  for (size_t pos = 0; pos < nargs && pos < nparams && nvars > 0; pos++) {
    const size_t idx = order != NULL ? order[pos] : pos;
    const MsTy pat = ms_ty_params(types, callee)[idx].ty, act = arg_tys[idx];
    if (act == MS_TY_NONE || ms_ty_is_invalid(types, act) || !ms_ty_has_variable(types, pat) ||
        unify_argument(types, pat, act, variables, nvars, bound)) continue;
    MsTyList fresh = {0};
    for (size_t at = 0; at < nvars; at++) ms_ty_list_push(&fresh, MS_TY_NONE);
    bool alone = unify_argument(types, pat, act, variables, nvars, fresh.ptr);
    if (!alone && ms_ty_kind(types, act) == MS_TY_FUNCTION && ms_ty_has_invalid(types, act)) {
      for (size_t at = 0; at < nvars; at++) fresh.ptr[at] = MS_TY_NONE;
      alone = !ms_check_unify_ext(types, pat, act, variables, nvars, fresh.ptr, true);
    }
    ms_ty_list_free(&fresh);
    if (alone) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "conflicting generic inference; arguments imply different types for one type "
                                     "parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)");
      out->conflict = idx;
      for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&out->args, bound[i]);
      return fail_instance(out, MS_CODE(3080, 0), &text);
    }
  }
  const MsTy result = ms_ty_result(types, callee);
  if (expected_result != MS_TY_NONE && ms_ty_is(types, expected_result, MS_BUILTIN_Nullable) &&
      ms_ty_arg_count(types, expected_result) == 1 && ms_ty_kind(types, result) != MS_TY_VARIABLE &&
      !ms_ty_is(types, result, MS_BUILTIN_Nullable)) {
    expected_result = ms_ty_args(types, expected_result)[0];
  }
  MsTyList from_arguments = {0};
  for (size_t at = 0; at < nvars; at++) ms_ty_list_push(&from_arguments, bound[at]);
  if (expected_result != MS_TY_NONE && !ms_ty_is_invalid(types, expected_result) && nvars > 0 &&
      ms_ty_has_variable(types, result) && !unify_commit(types, result, expected_result, variables, nvars, bound)) {
    const size_t parts = ms_ty_arg_count(types, result);
    for (size_t part = 0; ms_ty_row(types, result)->id == ms_ty_row(types, expected_result)->id &&
                          parts == ms_ty_arg_count(types, expected_result) && part < parts; part++) {
      const MsTy pat = ms_ty_args(types, result)[part], wanted = ms_ty_args(types, expected_result)[part];
      for (size_t at = 0; at < nvars; at++) {
        if (variables[at] == pat && bound[at] != MS_TY_NONE &&
            ((ms_ty_is(types, wanted, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, wanted) == 1 && ms_ty_args(types, wanted)[0] == bound[at]) ||
             (ms_ty_kind(types, wanted) == MS_TY_CONTRACT && ms_ty_kind(types, bound[at]) != MS_TY_CONTRACT &&
              ms_check_implements(program, bound[at], wanted)))) {
          bound[at] = wanted;
        }
      }
      (void)unify_commit(types, pat, wanted, variables, nvars, bound);
    }
  }
  /* A written type argument is the instance: the expected result may widen only what was inferred. */
  for (size_t at = 0; at < nexplicit; at++) if (from_arguments.ptr[at] != MS_TY_NONE) bound[at] = from_arguments.ptr[at];
  for (size_t at = 0; at < nvars; at++) {
    const MsTyVariable *rec = ms_ty_variable(types, variables[at]);
    if (from_arguments.ptr[at] == MS_TY_NONE && bound[at] != MS_TY_NONE && rec != NULL && rec->default_ty != MS_TY_NONE &&
        ms_ty_kind(types, bound[at]) == MS_TY_VARIABLE && !is_own(variables, nvars, bound[at])) bound[at] = MS_TY_NONE;
  }
  ms_ty_list_free(&from_arguments);
  for (size_t i = 0; i < nvars; i++) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, variables[i]);
    if (bound[i] != MS_TY_NONE || rec == NULL || rec->default_ty == MS_TY_NONE) continue;
    MsTyList kv = {0}, ka = {0};
    for (size_t at = 0; at < nvars; at++) if (bound[at] != MS_TY_NONE) { ms_ty_list_push(&kv, variables[at]); ms_ty_list_push(&ka, bound[at]); }
    bound[i] = ms_ty_subst(&program->types, rec->default_ty, kv.ptr, ka.ptr, kv.len);
    ms_ty_list_free(&kv); ms_ty_list_free(&ka);
  }
  for (size_t i = 0; i < nvars; i++) {
    if (bound[i] == MS_TY_NONE) { ms_check_missing_message(program, name, variables, nvars, bound, out); return false; }
  }
  for (size_t i = 0; i < nvars; i++) {
    MsString why = ms_string_empty();
    if (!ms_check_bounds_hold_with(program, variables[i], bound[i], variables, bound, nvars,
                                   i < nexplicit ? "use a type that implements it" : "pass a type that already implements it", &why, &out->code)) {
      out->message = why;
      return false;
    }
  }
  for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&out->args, bound[i]);
  out->ty = ms_ty_subst(types, callee, variables, bound, nvars);
  return true;
}

bool ms_check_instantiate(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars, MsSpan name,
                          const MsTy *explicit_args, size_t nexplicit, const MsTy *arg_tys, size_t nargs,
                          const size_t *order, MsTy expected_result, MsInstance *out) {
  MsTyList bound = {0};
  for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&bound, MS_TY_NONE);
  const bool ok = infer(program, callee, variables, nvars, name, explicit_args, nexplicit, arg_tys, nargs, order, expected_result, out, bound.ptr);
  ms_ty_list_free(&bound);
  return ok;
}
