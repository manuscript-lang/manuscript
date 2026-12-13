/* compiler/check/calls.c: call target resolution, generic instantiation, argument typing, and call facts. */
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"

/* ---- target resolution & function param queries (formerly call_target.c) ---- */

static void target_free(Target *t) {
  ms_ty_list_free(&t->vars); ms_ty_list_free(&t->explicit_args);
  ms_ty_list_free(&t->outer_vars); ms_ty_list_free(&t->outer_args);
  ms_strbuild_free(&t->name_text);
}

static MsTy call_fn_ty(Body *body, const MsTyParamList *params, MsTy result, bool result_ref) {
  return ms_ty_function(&body->program->types, body->program->names, params->ptr, (uint32_t)params->len, result, result_ref);
}

static void copy_vars(Target *target, const MsTy *vars, size_t count) {
  for (size_t i = 0; i < count; i++) ms_ty_list_push(&target->vars, vars[i]);
}

static MsTy quiet_expr(Body *body, const MsExpr *expr, MsTy expected) {
  const bool q = body->quiet;
  body->quiet = true;
  const MsTy ty = body_expr(body, expr, expected);
  body->quiet = q;
  return ty;
}

static void constructor_target(Body *body, Target *target, MsTy owner, const MsTyParamList *fields) {
  target->constructor = true;
  target->nominal = owner;
  target->sig = call_fn_ty(body, fields, owner, false);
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
    if (sym->decl != NULL && sym->decl->kind == MS_D_TYPE) { target->ast = &sym->decl->u.type.fields; target->ast_module = sym->module; }
    return true;
  }
  if (sym->ty == MS_TY_NONE || ms_ty_kind(&body->program->types, sym->ty) != MS_TY_FUNCTION) return false;
  target->sig = sym->ty;
  const MsSpan written = ms_names_span(body->program->names, sym->name);
  target->constructor = !ms_check_is_user_module(body->program, sym->module) &&
                        (ms_span_is_text(written, "ok") || ms_span_is_text(written, "error") || ms_span_is_text(written, "some"));
  copy_vars(target, body->program->symbol_vars.ptr + sym->var_at, sym->var_count);
  if (sym->decl != NULL && sym->decl->kind == MS_D_FN) { target->ast = &sym->decl->u.fn.params; target->ast_module = sym->module; }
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
  const MsTy receiver = quiet_expr(body, value->u.member.left, MS_TY_NONE);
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
  const MsSymbol *sym = value->kind == MS_E_NAME && body_find_local(body, value->u.sym) == NULL ? body_find_symbol(body, value->u.sym) : NULL;
  if (sym == NULL || sym->decl == NULL || sym->decl->kind != MS_D_FN || (check != MS_TY_NONE && check != sym->ty)) return NULL;
  *module = sym->module;
  return &sym->decl->u.fn.params;
}

const MsParams *body_function_names(Body *body, const MsExpr *value, MsTy ty) { return member_fn_params(body, value, ty, true, NULL); }

static bool is_ok_or_value(Body *body, const MsExpr *value) {
  const MsExpr *m = value->kind == MS_E_APPLY ? value->u.apply.left : value;
  if (m->kind != MS_E_MEMBER || !ms_span_is_text(ms_names_span(body->program->names, m->u.member.name), "ok_or")) return false;
  const MsTy receiver = quiet_expr(body, m->u.member.left, MS_TY_NONE);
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
                      ms_span_is_text(ms_names_span(body->program->names, ms_ty_row(types, p.ty)->name), "Error") && is_ok_or_value(body, value);
    if (miss || (i < ast->len && body_param_omittable(body, ast->ptr[i]))) { p.flags |= MS_PARAM_LIFTED; lifted = true; }
    ms_ty_param_list_push(&params, p);
  }
  const MsTy result = lifted ? call_fn_ty(body, &params, ms_ty_result(types, ty), ms_ty_result_ref(types, ty)) : ty;
  ms_ty_param_list_free(&params);
  return result;
}

static MsTy call_signature(Body *body, MsPos pos, MsTy ty, bool *c_fn) {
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
    target->sig = call_signature(body, callee->pos, shown, &target->c_fn);
    target->ast = local->fn_params; target->names = local->fn_names; target->ast_module = local->fn_module;
    return target->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, target->sig) == MS_TY_FUNCTION;
  }
  const MsSymbol *sym = body_find_symbol(body, callee->u.sym);
  if (sym == NULL && body->resolver.self != MS_TY_NONE && ms_span_is_text(ms_names_span(body->program->names, callee->u.sym), "Self")) {
    const MsDef *home = body_def(body, body->resolver.self);
    sym = home != NULL && ms_ty_kind(&body->program->types, body->resolver.self) == MS_TY_TYPE ? &body->program->symbols.ptr[home->symbol] : NULL;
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
                     (ast != NULL ? at < ast->len && body_param_omittable(body, ast->ptr[at]) : ms_ty_is(&body->program->types, p->ty, MS_BUILTIN_Nullable));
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
  MsTy owner = receiver;
  bool via_shared = false;
  if (found.len == 0) {
    const MsTy inner = body_shared_inner(&body->program->types, receiver);
    if (inner != MS_TY_NONE) {
      const MsName inner_called = ms_span_is_text(text, MS_INDEX_SET)
                                      ? ms_names_intern(body->program->names, ms_span_of_text(ms_ty_is(&body->program->types, inner, MS_BUILTIN_Map) ? "add" : "set"))
                                      : callee->u.member.name;
      ms_check_find_method(body->program, inner, inner_called, &found);
      if (found.len != 0) { owner = inner; via_shared = true; }
    }
  }
  size_t fitting = 0;
  const MsMethodMatch *match = found.len != 0 ? &found.ptr[0] : NULL;
  for (size_t i = 0; i < found.len; i++) if (fits_arguments(body, &found.ptr[i], target->nargs)) { if (fitting++ == 0) match = &found.ptr[i]; }
  if (found.len != 0 && fitting >= 2) {
    if (!body->quiet) ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_RESOLUTION, "ambiguous member %N on %T; more than one method provides it", callee->u.member.name, owner);
    ms_method_match_list_free(&found);
    body_set_ref(body, callee->id, target->ref);
    return false;
  }
  const bool ok = found.len != 0;
  if (ok) {
    target->sig = match->ty; target->receiver = callee->u.member.left; target->ref = body_method_ref(match, owner);
    body_check_ptr_access(body, callee, owner);
    if (match->entry != NULL) {
      target->ast = &match->entry->source->func.params; target->ast_module = match->entry->module;
      target->receiver_flags = (uint8_t)((match->entry->source->mutating ? MS_PARAM_VAR : 0) | (match->entry->source->consuming ? MS_PARAM_MOVE : 0));
      const size_t shared = match->entry->shared, rest = match->entry->variables.len - shared;
      if (rest != 0) copy_vars(target, match->entry->variables.ptr + shared, rest);
      for (size_t at = 0; at < shared && at < ms_ty_arg_count(&body->program->types, owner); at++) {
        ms_ty_list_push(&target->outer_vars, match->entry->variables.ptr[at]);
        ms_ty_list_push(&target->outer_args, ms_ty_args(&body->program->types, owner)[at]);
      }
    } else if (match->operation != NULL) {
      const MsMethod *declared = ms_check_operation_declaration(body->program, match->contract, match->operation);
      target->receiver_flags = declared == NULL ? 0 : (uint8_t)((declared->mutating ? MS_PARAM_VAR : 0) | (declared->consuming ? MS_PARAM_MOVE : 0));
      copy_vars(target, match->operation->variables.ptr, match->operation->variables.len);
      const MsDef *home = match->contract != MS_TY_NONE ? body_def(body, match->contract) : NULL;
      for (size_t at = 0; home != NULL && at < home->variables.len && at < ms_ty_arg_count(&body->program->types, match->contract); at++) {
        ms_ty_list_push(&target->outer_vars, home->variables.ptr[at]);
        ms_ty_list_push(&target->outer_args, ms_ty_args(&body->program->types, match->contract)[at]);
      }
      if (declared != NULL) {
        target->names = &declared->func.params;
        if (!match->native && home != NULL && home->symbol != 0) { target->ast = &declared->func.params; target->ast_module = body->program->symbols.ptr[home->symbol].module; }
      }
    }
    if (via_shared) {
      if ((target->receiver_flags & MS_PARAM_VAR) != 0) {
        if (!body->quiet) {
          ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_TYPE,
                           "cannot call mutating method %N directly on %T; call `.edit()` first to modify a copy-on-write borrow",
                           callee->u.member.name, receiver);
        }
        ms_method_match_list_free(&found);
        body_set_ref(body, callee->id, target->ref);
        return false;
      }
      if ((target->receiver_flags & MS_PARAM_MOVE) != 0) {
        if (!body->quiet) {
          ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_TYPE,
                           "cannot call consuming method %N directly on %T; call `.take()` first to unwrap it",
                           callee->u.member.name, receiver);
        }
        ms_method_match_list_free(&found);
        body_set_ref(body, callee->id, target->ref);
        return false;
      }
      body_add_shared_borrow(body, callee->u.member.left, receiver, owner);
    }
  }
  ms_method_match_list_free(&found);
  if (!ok) body_report_unknown_member(body, callee, receiver);
  body_set_ref(body, callee->id, target->ref);
  return ok;
}

static bool plain_literal(const MsExpr *expr) {
  if (expr->kind == MS_E_NUMBER || (expr->kind == MS_E_UNARY && expr->op == MS_U_NEG)) return (expr->kind == MS_E_NUMBER ? expr : expr->u.bin.left)->kind == MS_E_NUMBER;
  for (uint32_t i = 0; expr->kind == MS_E_LIST && i < expr->u.list.len; i++) if (!plain_literal(expr->u.list.ptr[i])) return false;
  return expr->kind == MS_E_LIST;
}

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
  if (adopts) adopts = quiet_expr(body, left, expected) == expected;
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
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) && left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left;
  const MsSymbol *sym = NULL;
  bool from_ns = false;
  if (named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL) sym = body_find_symbol(body, named->u.sym);
  else if (named->kind == MS_E_MEMBER) from_ns = body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &sym);
  if (sym != NULL && sym->kind == MS_SYMBOL_TYPE) {
    if (ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Result) && body_report_type_member(body, callee->pos, sym->ty, callee->u.member.name, true)) return false;
    if (applied) { body_set_ref(body, named->id, body_symbol_ref(body, sym)); if (!body_resolve_head_args(body, left, sym, &target->explicit_args)) return false; }
    body_set_ref(body, left->id, body_symbol_ref(body, sym)); body_set_type(body, left->id, sym->ty);
    return !body_report_type_member(body, callee->pos, sym->ty, callee->u.member.name, true) && case_target(body, callee, callee->u.member.name, sym->ty, target);
  }
  if (!applied && !from_ns && named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL && sym == NULL &&
      body_report_primitive_member(body, left, callee->pos, callee->u.member.name, true)) return false;
  const MsTy receiver = receiver_type(body, callee, expected);
  MsTy field = MS_TY_NONE;
  uint32_t index = 0;
  if (body_field(body, receiver, callee->u.member.name, &field, &index)) {
    target->sig = field; target->ref = (MsRef){.kind = MS_REF_FIELD, .index = index, .owner = receiver};
    body_set_ref(body, callee->id, target->ref);
    return ms_ty_kind(&body->program->types, field) == MS_TY_FUNCTION;
  }
  const MsTy shared_inner = body_shared_inner(&body->program->types, receiver);
  if (shared_inner != MS_TY_NONE && body_field(body, shared_inner, callee->u.member.name, &field, &index)) {
    if (ms_ty_kind(&body->program->types, shared_inner) == MS_TY_TYPE) {
      (void)body_opaque_deniedf(body, callee->pos, shared_inner, MS_CHECK_TYPE, "field %N is hidden", callee->u.member.name);
    }
    body_add_shared_borrow(body, callee->u.member.left, receiver, shared_inner);
    target->sig = field; target->ref = (MsRef){.kind = MS_REF_FIELD, .index = index, .owner = shared_inner};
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
    if (body_find_namespace_member(body, left->u.member.left, left->u.member.name, left->pos, false, &ns_sym)) return ns_sym != NULL;
    const MsTy recv = quiet_expr(body, left->u.member.left, MS_TY_NONE);
    MsTy field = MS_TY_NONE;
    uint32_t at = 0;
    MsMethodMatchList found = {0};
    if (recv != MS_TY_NONE && !body_field(body, recv, left->u.member.name, &field, &at)) ms_check_find_method(body->program, recv, left->u.member.name, &found);
    const bool method = found.len != 0;
    ms_method_match_list_free(&found);
    return method;
  }
  return callee->u.apply.value == NULL || (left->kind == MS_E_NAME && body_find_local(body, left->u.sym) == NULL && body_find_symbol(body, left->u.sym) != NULL);
}

static bool resolve_target(Body *body, const MsExpr *callee, MsTy expected, Target *target) {
  if (is_type_apply(body, callee)) {
    body_resolve_type_args(body, callee->u.apply.types.ptr, callee->u.apply.types.len, &target->explicit_args);
    const bool ok = resolve_target(body, callee->u.apply.left, expected, target);
    body_set_type(body, callee->id, target->sig);
    return ok;
  }
  if (callee->kind == MS_E_NAME) return name_target(body, callee, expected, target);
  if (callee->kind == MS_E_MEMBER) return member_target(body, callee, expected, target);
  target->sig = call_signature(body, callee->pos, body_expr(body, callee, MS_TY_NONE), &target->c_fn);
  target->ref = (MsRef){0};
  return target->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, target->sig) == MS_TY_FUNCTION;
}

/* ---- generic instantiation ---- */

void ms_instance_free(MsInstance *instance) {
  ms_ty_list_free(&instance->args); ms_ty_list_free(&instance->unbound); ms_string_release(&instance->message);
  *instance = (MsInstance){.message = ms_string_empty(), .conflict = SIZE_MAX};
}

static bool fail_instance(MsInstance *out, MsCode code, MsStrBuild *text) {
  out->message = ms_strbuild_finish(text); out->code = code; return false;
}

static bool ty_in(const MsTy *vars, size_t count, MsTy ty) {
  for (size_t i = 0; i < count; i++) if (vars[i] == ty) return true;
  return false;
}

static bool unify_commit(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound) {
  MsTy stack[16];
  MsTyList heap = {0};
  MsTy *trial = count <= 16 ? stack : NULL;
  if (trial == NULL) { for (size_t i = 0; i < count; i++) ms_ty_list_push(&heap, bound[i]); trial = heap.ptr; }
  else for (size_t i = 0; i < count; i++) trial[i] = bound[i];
  const bool ok = ms_check_unify(types, pattern, actual, vars, count, trial);
  for (size_t i = 0; ok && i < count; i++) bound[i] = trial[i];
  ms_ty_list_free(&heap);
  return ok;
}

static bool unify_argument(const MsTyTable *types, MsTy pattern, MsTy actual, const MsTy *vars, size_t count, MsTy *bound) {
  if (unify_commit(types, pattern, actual, vars, count, bound)) return true;
  const MsTy inner = ms_ty_unwrap_nullable(types, pattern);
  return inner != MS_TY_NONE && unify_commit(types, inner, actual, vars, count, bound);
}

static bool instantiate(MsCheckProgram *program, MsTy callee, const MsTy *variables, size_t nvars, MsSpan name,
                        const MsTy *explicit_args, size_t nexplicit, const MsTy *arg_tys, size_t nargs,
                        const size_t *order, MsTy expected_result, MsInstance *out) {
  MsTyTable *types = &program->types;
  *out = (MsInstance){.ty = callee, .message = ms_string_empty(), .conflict = SIZE_MAX};
  if (nexplicit > nvars) {
    MsStrBuild text = ms_strbuild_new();
    if (nvars == 0) ms_check_appendf(program, &text, "nongeneric function cannot take type arguments; remove the [...] after %S", name);
    else ms_check_appendf(program, &text, "generic arity mismatch; expected %zu type arguments, found %zu", nvars, nexplicit);
    return fail_instance(out, nvars == 0 ? MS_CHECK_TYPE : MS_CODE(3080, 0), &text);
  }
  MsTy *bound = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nvars + 1);
  MsTy *from_args = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nvars + 1);
  MsTy *fresh = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nvars + 1);
  for (size_t i = 0; i < nexplicit; i++) bound[i] = ms_ty_is_invalid(types, explicit_args[i]) ? MS_TY_NONE : explicit_args[i];
  const size_t nparams = ms_ty_param_count(types, callee);
  for (size_t pos = 0; pos < nargs && pos < nparams && nvars > 0; pos++) {
    const size_t idx = order != NULL ? order[pos] : pos;
    const MsTy pat = ms_ty_params(types, callee)[idx].ty, act = arg_tys[idx];
    if (act == MS_TY_NONE || ms_ty_is_invalid(types, act) || !ms_ty_has_variable(types, pat) || unify_argument(types, pat, act, variables, nvars, bound)) continue;
    for (size_t at = 0; at < nvars; at++) fresh[at] = MS_TY_NONE;
    bool alone = unify_argument(types, pat, act, variables, nvars, fresh);
    if (!alone && ms_ty_kind(types, act) == MS_TY_FUNCTION && ms_ty_has_invalid(types, act)) {
      for (size_t at = 0; at < nvars; at++) fresh[at] = MS_TY_NONE;
      alone = !ms_check_unify_ext(types, pat, act, variables, nvars, fresh, true);
    }
    if (alone) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "conflicting generic inference; arguments imply different types for one type parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)");
      out->conflict = idx;
      for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&out->args, bound[i]);
      return fail_instance(out, MS_CODE(3080, 0), &text);
    }
  }
  const MsTy result = ms_ty_result(types, callee);
  if (expected_result != MS_TY_NONE && ms_ty_is(types, expected_result, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, expected_result) == 1 &&
      ms_ty_kind(types, result) != MS_TY_VARIABLE && !ms_ty_is(types, result, MS_BUILTIN_Nullable)) expected_result = ms_ty_args(types, expected_result)[0];
  for (size_t at = 0; at < nvars; at++) from_args[at] = bound[at];
  if (expected_result != MS_TY_NONE && !ms_ty_is_invalid(types, expected_result) && nvars > 0 && ms_ty_has_variable(types, result) &&
      !unify_commit(types, result, expected_result, variables, nvars, bound)) {
    const size_t parts = ms_ty_arg_count(types, result);
    for (size_t part = 0; ms_ty_row(types, result)->id == ms_ty_row(types, expected_result)->id && parts == ms_ty_arg_count(types, expected_result) && part < parts; part++) {
      const MsTy pat = ms_ty_args(types, result)[part], wanted = ms_ty_args(types, expected_result)[part];
      for (size_t at = 0; at < nvars; at++) {
        if (variables[at] == pat && bound[at] != MS_TY_NONE &&
            ((ms_ty_is(types, wanted, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, wanted) == 1 && ms_ty_args(types, wanted)[0] == bound[at]) ||
             (ms_ty_kind(types, wanted) == MS_TY_CONTRACT && ms_ty_kind(types, bound[at]) != MS_TY_CONTRACT && ms_check_implements(program, bound[at], wanted)))) {
          bound[at] = wanted;
        }
      }
      (void)unify_commit(types, pat, wanted, variables, nvars, bound);
    }
  }
  for (size_t at = 0; at < nexplicit; at++) if (from_args[at] != MS_TY_NONE) bound[at] = from_args[at];
  for (size_t at = 0; at < nvars; at++) {
    const MsTyVariable *rec = ms_ty_variable(types, variables[at]);
    if (from_args[at] == MS_TY_NONE && bound[at] != MS_TY_NONE && rec != NULL && rec->default_ty != MS_TY_NONE &&
        ms_ty_kind(types, bound[at]) == MS_TY_VARIABLE && !ty_in(variables, nvars, bound[at])) bound[at] = MS_TY_NONE;
  }
  for (size_t i = 0; i < nvars; i++) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, variables[i]);
    if (bound[i] != MS_TY_NONE || rec == NULL || rec->default_ty == MS_TY_NONE) continue;
    MsTy *kv = from_args, *ka = fresh;
    size_t nk = 0;
    for (size_t at = 0; at < nvars; at++) if (bound[at] != MS_TY_NONE) { kv[nk] = variables[at]; ka[nk++] = bound[at]; }
    bound[i] = ms_ty_subst(&program->types, rec->default_ty, kv, ka, nk);
  }
  for (size_t i = 0; i < nvars; i++) if (bound[i] == MS_TY_NONE) { ms_check_missing_message(program, name, variables, nvars, bound, out); return false; }
  for (size_t i = 0; i < nvars; i++) {
    MsString why = ms_string_empty();
    if (!ms_check_bounds_hold_with(program, variables[i], bound[i], variables, bound, nvars,
                                   i < nexplicit ? "use a type that implements it" : "pass a type that already implements it", &why, &out->code)) {
      out->message = why; return false;
    }
  }
  for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&out->args, bound[i]);
  out->ty = ms_ty_subst(types, callee, variables, bound, nvars);
  return true;
}

/* ---- argument matching, typing, and call fact recording ---- */

bool body_mentions_vars(const MsTyTable *types, MsTy ty, const MsTyList *vars) {
  if (!ms_ty_has_variable(types, ty)) return false;
  if (ty_in(vars->ptr, vars->len, ty)) return true;
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) if (body_mentions_vars(types, ms_ty_args(types, ty)[i], vars)) return true;
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) if (body_mentions_vars(types, ms_ty_params(types, ty)[i].ty, vars)) return true;
  return ms_ty_kind(types, ty) == MS_TY_FUNCTION && body_mentions_vars(types, ms_ty_result(types, ty), vars);
}

static void fill_known(const Target *target, const MsTy *bound, const MsTy *hint, MsTy known[16]) {
  for (size_t at = 0; at < target->vars.len && at < 16; at++) known[at] = bound[at] != MS_TY_NONE ? bound[at] : hint[at];
}

static void match_args(const Body *body, const Target *target, const MsExpr *call, Matched *matched) {
  const MsTyTable *types = &body->program->types;
  const size_t nparams = ms_ty_param_count(types, target->sig);
  size_t cursor = 0;
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at];
    if (arg->has_name) {
      size_t index = 0;
      bool found = false;
      for (size_t p = 0; p < nparams; p++) if (target_param_name(body, target, p) == arg->name) { index = p; found = !target_positional(body, target, p); break; }
      matched->state[at] = !found ? ARG_UNKNOWN : matched->slot[index] >= 0 ? ARG_DUPLICATE : ARG_MATCHED;
      if (matched->state[at] == ARG_MATCHED) matched->slot[index] = (int32_t)at;
      continue;
    }
    while (cursor < nparams && matched->slot[cursor] >= 0) cursor++;
    if (target->nominal != MS_TY_NONE && ms_ty_is(types, target->nominal, MS_BUILTIN_List)) cursor = nparams;
    matched->state[at] = cursor < nparams ? ARG_MATCHED : ARG_EXTRA;
    if (cursor < nparams) matched->slot[cursor] = (int32_t)at;
  }
}

static bool unapplied(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_arg_count(types, ty) == 0) return false;
  const uint32_t at = ms_ty_row(types, ty)->def;
  const MsDef *def = at == 0 ? NULL : ms_defs_get(&body->program->defs, at);
  if (def == NULL || def->variables.len != ms_ty_arg_count(types, ty)) return false;
  for (size_t i = 0; i < def->variables.len; i++) if (ms_ty_args(types, ty)[i] != def->variables.ptr[i]) return false;
  return true;
}

static MsTy expected_param(Body *body, const Target *target, MsTy param, const MsTy *bound) {
  size_t known = 0;
  MsTy vars[16], args[16];
  for (size_t i = 0; i < target->vars.len && i < 16; i++) if (bound[i] != MS_TY_NONE) { vars[known] = target->vars.ptr[i]; args[known++] = bound[i]; }
  return known == 0 ? param : ms_ty_subst(&body->program->types, param, vars, args, known);
}

static void result_hint(Body *body, const Target *target, MsTy expected, MsTy *hint) {
  const MsTyTable *types = &body->program->types;
  const size_t count = target->vars.len;
  const MsTy result = target->sig == MS_TY_NONE ? MS_TY_NONE : ms_ty_result(types, target->sig);
  const MsTy inner = expected != MS_TY_NONE ? ms_ty_unwrap_nullable(types, expected) : MS_TY_NONE;
  if (inner != MS_TY_NONE && result != MS_TY_NONE && !ms_ty_is(types, result, MS_BUILTIN_Nullable)) expected = inner;
  if (body->c_call_arg && expected != MS_TY_NONE && body_is_raw_ptr(types, expected) && ms_ty_is(types, ms_ty_args(types, expected)[0], MS_BUILTIN_Void)) return;
  if (expected == MS_TY_NONE || ms_ty_is_invalid(types, expected) || count == 0 || count > 16 || result == MS_TY_NONE ||
      !ms_ty_has_variable(types, result) || body_has_foreign_variable(body, expected)) return;
  MsTy trial[16] = {0};
  if (ms_check_unify(types, result, expected, target->vars.ptr, count, trial)) for (size_t i = 0; i < count; i++) hint[i] = trial[i];
}

static MsTy with_context_modes(Body *body, MsTy param, MsTy arg) {
  const MsTyTable *types = &body->program->types;
  if (arg == MS_TY_NONE || param == MS_TY_NONE || ms_ty_kind(types, arg) != MS_TY_FUNCTION ||
      ms_ty_kind(types, param) != MS_TY_FUNCTION || ms_ty_param_count(types, arg) != ms_ty_param_count(types, param)) return arg;
  MsTyParamList params = {0};
  const uint8_t modes = MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD;
  for (size_t i = 0; i < ms_ty_param_count(types, arg); i++) {
    MsTyParam entry = ms_ty_params(types, arg)[i];
    entry.flags = (uint8_t)((entry.flags & ~modes) | (ms_ty_params(types, param)[i].flags & modes));
    ms_ty_param_list_push(&params, entry);
  }
  const MsTy adapted = call_fn_ty(body, &params, ms_ty_result(types, arg), ms_ty_result_ref(types, arg));
  ms_ty_param_list_free(&params);
  return adapted;
}

static bool is_empty_literal(const MsExpr *expr) { return (expr->kind == MS_E_LIST && expr->u.list.len == 0) || (expr->kind == MS_E_MAP && expr->u.map.len == 0); }

static MsTy hint_for(const Target *target, MsTy variable, const MsTy *hint) {
  for (size_t at = 0; at < target->vars.len && at < 16; at++) if (target->vars.ptr[at] == variable) return hint[at];
  return MS_TY_NONE;
}

static bool function_params_open(Body *body, const Target *target, MsTy param, const MsTy *bound) {
  const MsTyTable *types = &body->program->types;
  const MsTy unwrapped = ms_ty_unwrap_nullable(types, param);
  if (unwrapped != MS_TY_NONE) param = unwrapped;
  if (ms_ty_kind(types, param) != MS_TY_FUNCTION) return false;
  const MsTy known = expected_param(body, target, param, bound);
  for (size_t at = 0; at < ms_ty_param_count(types, known); at++) if (body_mentions_vars(types, ms_ty_params(types, known)[at].ty, &target->vars)) return true;
  return false;
}

static bool subscript_store(const Body *body, const MsExpr *call, const Target *target) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_MEMBER && target->receiver != NULL &&
         ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), MS_INDEX_SET) &&
         !ms_ty_is(&body->program->types, ms_facts_type(body->facts, target->receiver->id), MS_BUILTIN_Map);
}

static bool adopts_late(const Target *target, MsTy param, const MsExpr *value) {
  if (value->kind == MS_E_UNARY && value->op == MS_U_NEG) value = value->u.bin.left;
  return value->kind == MS_E_NUMBER && ty_in(target->vars.ptr, target->vars.len, param);
}

static void type_args(Body *body, const Target *target, const MsExpr *call, const Matched *matched, MsTy *arg_tys, MsTy *bound, const MsTy *hint) {
  const MsTyTable *types = &body->program->types;
  const size_t nargs = call->u.call.args.len;
  bool *const typed = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, nargs + 1 + matched->count + 1);
  bool *const waited = typed + nargs + 1;
  bool has_lambda = false;
  for (size_t at = 0; at < nargs; at++) {
    has_lambda = has_lambda || call->u.call.args.ptr[at].value->kind == MS_E_LAMBDA;
    for (size_t slot = 0; slot < matched->count && !has_lambda; slot++) {
      has_lambda = matched->slot[slot] == (int32_t)at && adopts_late(target, ms_ty_params(types, target->sig)[slot].ty, call->u.call.args.ptr[at].value);
    }
  }
  const size_t rounds = has_lambda ? nargs * (nargs + 1) : nargs;
  for (size_t round = 0; round < rounds; round++) {
    const size_t written = round % nargs, pass = round / nargs;
    size_t index = 0;
    while (index < matched->count && matched->slot[index] != (int32_t)written) index++;
    if (index == matched->count) continue;
    const MsTy param = ms_ty_params(types, target->sig)[index].ty;
    const MsArg *arg = &call->u.call.args.ptr[matched->slot[index]];
    const bool lambda = arg->value->kind == MS_E_LAMBDA;
    if ((lambda || adopts_late(target, param, arg->value)) != (pass >= 1) || typed[written]) continue;
    if (lambda && pass < nargs && function_params_open(body, target, param, bound)) continue;
    typed[written] = true;
    const Context ctx = {.target = target, .index = index};
    MsTy wanted = expected_param(body, target, param, bound);
    if (adopts_late(target, param, arg->value)) {
      const MsTy inner = ms_ty_unwrap_nullable(types, wanted);
      const MsBuiltin fixed = ms_ty_builtin(types, inner != MS_TY_NONE ? inner : wanted);
      wanted = ms_builtin_is_int(fixed) || ms_builtin_is_float(fixed) ? wanted : param;
    }
    bool open = body_mentions_vars(types, wanted, &target->vars), by_hint = false;
    if (open && (!ty_in(target->vars.ptr, target->vars.len, wanted) ||
                 (target->constructor && ms_ty_is(types, ms_ty_result(types, target->sig), MS_BUILTIN_Result) && hint_for(target, wanted, hint) != MS_TY_NONE))) {
      MsTy known[16] = {0};
      fill_known(target, bound, hint, known);
      wanted = expected_param(body, target, param, known);
      open = body_mentions_vars(types, wanted, &target->vars);
      by_hint = !open && ms_ty_kind(types, wanted) == MS_TY_FUNCTION && arg->value->kind == MS_E_NAME;
    }
    const bool lit_or_bare = arg->value->kind == MS_E_LIST || arg->value->kind == MS_E_MAP || ty_in(target->vars.ptr, target->vars.len, wanted);
    const bool quiet_before = body->quiet, defer_before = body->defer_uninferred, c_call_before = body->c_call_arg;
    const uint32_t uninferred = body->uninferred;
    const MsExpr *c_ptr_before = body->c_ptr_arg;
    body->quiet = quiet_before || (open && is_empty_literal(arg->value));
    body->defer_uninferred = open;
    body->c_call_arg = body_is_c_call(body, target->ref, target->c_fn);
    body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value, target->c_fn);
    const bool position = !open && !by_hint && written == 0 && subscript_store(body, call, target) && ms_ty_is(types, wanted, MS_BUILTIN_Int);
    const uint8_t pflags = ms_ty_params(types, target->sig)[index].flags;
    if (position) {
      arg_tys[index] = body_subscript(body, arg->value);
    } else if (open || by_hint) {
      arg_tys[index] = body_expr(body, arg->value, lit_or_bare ? MS_TY_NONE : wanted);
    } else if (!lambda && ms_ty_param_borrows(types, pflags, wanted)) {
      const MsTy got = body_expr(body, arg->value, wanted);
      const MsTy inner = body_shared_inner(types, got);
      if (inner != MS_TY_NONE && !body_is_assignable(body, got, wanted) && body_is_assignable(body, inner, wanted)) {
        body_add_shared_borrow(body, arg->value, got, inner);
        body_convert(body, arg->value, inner, wanted);
        arg_tys[index] = inner;
      } else {
        body_check_assignable(body, arg->value, got, wanted, ctx);
        arg_tys[index] = got;
      }
    } else {
      arg_tys[index] = body_expect(body, arg->value, wanted, ctx);
    }
    body->c_ptr_arg = c_ptr_before; body->c_call_arg = c_call_before; body->quiet = quiet_before; body->defer_uninferred = defer_before;
    waited[index] = body->uninferred != uninferred;
    if (by_hint && arg_tys[index] != MS_TY_NONE && ms_ty_kind(types, arg_tys[index]) == MS_TY_FUNCTION &&
        ms_ty_param_count(types, arg_tys[index]) == ms_ty_param_count(types, wanted)) body_check_assignable(body, arg->value, arg_tys[index], wanted, ctx);
    arg_tys[index] = with_context_modes(body, param, unapplied(body, arg_tys[index]) ? MS_TY_NONE : arg_tys[index]);
    const bool echoes = open && arg_tys[index] == wanted;
    if (target->vars.len != 0 && target->vars.len <= 16 && arg_tys[index] != MS_TY_NONE && !echoes && !body_is_none_name(body, arg->value) &&
        !(ms_ty_kind(types, arg_tys[index]) == MS_TY_FUNCTION && unapplied(body, ms_ty_result(types, arg_tys[index]))) &&
        !body_report_callback_arity(body, target, arg->value, param, arg_tys[index])) {
      if (!ms_check_unify(types, param, arg_tys[index], target->vars.ptr, target->vars.len, bound)) (void)body_report_shape_mismatch(body, target, arg->value, param, arg_tys[index]);
    }
  }
  for (size_t index = 0; index < matched->count; index++) {
    if (matched->slot[index] < 0) continue;
    const MsTy param = ms_ty_params(types, target->sig)[index].ty;
    if (!body_mentions_vars(types, param, &target->vars)) continue;
    const MsExpr *value = call->u.call.args.ptr[matched->slot[index]].value;
    MsTy known[16] = {0};
    fill_known(target, bound, hint, known);
    const MsTy final = expected_param(body, target, param, known);
    const bool final_open = body_mentions_vars(types, final, &target->vars);
    if (is_empty_literal(value) && final_open && !body->quiet) body_report_empty_literal(body, value);
    if (arg_tys[index] == final && final_open && value->kind == MS_E_MEMBER) body_report_uninferred_case(body, value, final);
    if (waited[index] && final_open) { arg_tys[index] = body_expr(body, value, MS_TY_NONE); continue; }
    if ((arg_tys[index] == MS_TY_NONE || body_has_foreign_variable(body, arg_tys[index])) && !final_open) {
      const MsTy again = quiet_expr(body, value, final);
      if (again != MS_TY_NONE) arg_tys[index] = again;
    }
    if (arg_tys[index] != MS_TY_NONE && ms_ty_kind(types, final) == MS_TY_FUNCTION && ms_ty_kind(types, arg_tys[index]) == MS_TY_FUNCTION &&
        ms_ty_param_count(types, final) != ms_ty_param_count(types, arg_tys[index]) && !final_open) {
      body_check_assignable(body, value, arg_tys[index], final, (Context){.target = target, .index = index});
    } else if (arg_tys[index] != MS_TY_NONE) body_convert(body, value, arg_tys[index], final);
  }
}

static bool written_var(const MsTyTable *types, const MsExpr *value, MsTy given, size_t at) {
  return value->kind == MS_E_LAMBDA ? (at < value->u.lambda.params.len && value->u.lambda.params.ptr[at]->is_mutable)
                                    : (ms_ty_params(types, given)[at].flags & MS_PARAM_VAR) != 0;
}

static MsCallArg *build_args(Body *body, const Target *target, const MsExpr *call, const Matched *matched, uint32_t *count) {
  const MsTyTable *types = &body->program->types;
  const size_t offset = target->receiver != NULL ? 1 : 0;
  MsCallArg *args = MS_ARENA_NEW_ARRAY(&body->program->arena, MsCallArg, matched->count + offset);
  if (offset != 0) args[0] = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, target->receiver->id}, .flags = target->receiver_flags};
  const MsConversion *recv_shared = offset != 0 ? ms_facts_conversion_of(body->facts, target->receiver->id, MS_CONV_SHARED_BORROW) : NULL;
  for (size_t i = 0; offset != 0 && i < matched->count && (args[0].flags & MS_PARAM_VAR) == 0; i++) {
    const MsTy decl = ms_ty_params(types, target->sig)[i].ty;
    const MsTy recv = recv_shared != NULL ? recv_shared->to : ms_facts_type(body->facts, target->receiver->id);
    if (matched->slot[i] < 0 || recv == MS_TY_NONE || ms_ty_kind(types, decl) != MS_TY_FUNCTION) continue;
    const MsExpr *av = call->u.call.args.ptr[matched->slot[i]].value;
    const MsTy given = ms_facts_type(body->facts, av->id);
    for (size_t at = 0; given != MS_TY_NONE && ms_ty_kind(types, given) == MS_TY_FUNCTION &&
                        at < ms_ty_param_count(types, decl) && at < ms_ty_param_count(types, given); at++) {
      const MsTyParam *want = &ms_ty_params(types, decl)[at];
      for (size_t a = 0; (want->flags & MS_PARAM_VAR) != 0 && written_var(types, av, given, at) && a < ms_ty_arg_count(types, recv); a++) {
        if (ms_ty_args(types, recv)[a] == want->ty) args[0].flags |= MS_PARAM_VAR;
      }
    }
  }
  if (recv_shared != NULL && (args[0].flags & MS_PARAM_VAR) != 0 && !body->quiet) {
    const MsExpr *callee = call->u.call.callee;
    const MsName mname = callee->kind == MS_E_MEMBER ? callee->u.member.name : 0;
    ms_check_reportf(body->program, body->module, callee->pos, MS_CHECK_TYPE,
                     "cannot call mutating method %N directly on %T; call `.edit()` first to modify a copy-on-write borrow",
                     mname, recv_shared->from);
  }
  for (size_t i = 0; i < matched->count; i++) {
    const MsTyParam *param = &ms_ty_params(types, target->sig)[i];
    MsCallArg *out = &args[i + offset];
    out->flags = param->flags & (MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD);
    const MsExpr *def = target->ast != NULL && i < target->ast->len ? target->ast->ptr[i]->def : NULL;
    if (matched->slot[i] >= 0) {
      const MsArg *arg = &call->u.call.args.ptr[matched->slot[i]];
      *out = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, arg->value->id}, .label = arg->has_name ? arg->name : 0, .flags = out->flags};
    } else if (def != NULL) {
      *out = (MsCallArg){.source = MS_ARG_DEFAULT, .node = {target->ast_module, def->id}, .flags = out->flags};
    } else {
      out->source = (param->flags & MS_PARAM_LIFTED) != 0 && ms_ty_is(types, param->ty, MS_BUILTIN_Error) ? MS_ARG_MISSING_VALUE : MS_ARG_OMITTED;
    }
  }
  *count = (uint32_t)(matched->count + offset);
  return args;
}

static void settle_typed(Body *body, const Target *target, const MsTyList *args) {
  const MsTyTable *types = &body->program->types;
  MsTy from[16], to[16];
  size_t count = 0;
  for (size_t at = 0; at < target->vars.len && at < args->len && at < 16; at++) {
    if (!ms_ty_has_invalid(types, args->ptr[at]) && body_has_foreign_variable(body, target->vars.ptr[at])) { from[count] = target->vars.ptr[at]; to[count++] = args->ptr[at]; }
  }
  for (size_t at = target->journal; count != 0 && at < body->typed.len; at++) {
    const MsNode node = body->typed.ptr[at];
    const MsTy ty = body->facts->types[node];
    if (ty != MS_TY_NONE && ms_ty_has_variable(types, ty)) body->facts->types[node] = ms_ty_subst(&body->program->types, ty, from, to, count);
  }
  for (size_t at = target->calls_mark; count != 0 && at < body->facts->calls.len; at++) {
    MsCall *call = &body->facts->calls.ptr[at];
    call->callee_ty = ms_ty_subst(&body->program->types, call->callee_ty, from, to, count);
    if (call->type_arg_count != 0) {
      MsTy *fresh = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, call->type_arg_count);
      for (uint32_t i = 0; i < call->type_arg_count; i++) fresh[i] = ms_ty_subst(&body->program->types, call->type_args[i], from, to, count);
      call->type_args = fresh;
    }
  }
}

static MsTy finish_call(Body *body, const MsExpr *call, Target *target, const MsTy *arg_tys, const Matched *matched, MsTy expected, size_t diagnostics_before) {
  MsInstance instance = {0};
  MsTy sig = target->sig, partial = MS_TY_NONE;
  bool instantiated = true;
  MsTyList typed = {0};
  const MsTy *written = arg_tys;
  if (body->program->diagnostics.len > diagnostics_before && body_only_callback_diagnostics(body->program, diagnostics_before)) {
    for (size_t i = 0; i < matched->count; i++) ms_ty_list_push(&typed, ms_ty_has_invalid(&body->program->types, arg_tys[i]) ? MS_TY_NONE : arg_tys[i]);
    arg_tys = typed.ptr;
  }
  if (target->vars.len != 0 && typed.len == 0) {
    bool bare = false;
    for (size_t i = 0; i < matched->count; i++) bare = bare || (matched->slot[i] >= 0 && body_is_none_name(body, call->u.call.args.ptr[matched->slot[i]].value));
    for (size_t i = 0; bare && i < matched->count; i++) {
      ms_ty_list_push(&typed, matched->slot[i] >= 0 && body_is_none_name(body, call->u.call.args.ptr[matched->slot[i]].value) ? MS_TY_NONE : arg_tys[i]);
    }
    if (bare) arg_tys = typed.ptr;
  }
  if (target->vars.len != 0) {
    size_t *order = MS_ARENA_NEW_ARRAY(&body->program->arena, size_t, matched->count + 1);
    size_t ordered = 0;
    for (int32_t slot = 0; ordered < matched->count && slot < (int32_t)call->u.call.args.len; slot++) {
      for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] == slot) order[ordered++] = i;
    }
    for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] < 0) order[ordered++] = i;
    if (instantiate(body->program, target->sig, target->vars.ptr, target->vars.len, target->name, target->explicit_args.ptr,
                    target->explicit_args.len, arg_tys, matched->count, order, expected, &instance)) {
      if (target->outer_vars.len != 0) {
        for (size_t at = 0; at < instance.args.len; at++) {
          instance.args.ptr[at] = ms_ty_subst(&body->program->types, instance.args.ptr[at], target->outer_vars.ptr, target->outer_args.ptr, target->outer_vars.len);
        }
        instance.ty = ms_ty_subst(&body->program->types, target->sig, target->vars.ptr, instance.args.ptr, instance.args.len);
      }
      body_report_own_variables(body, call, target, &instance, diagnostics_before);
      sig = instance.ty;
      settle_typed(body, target, &instance.args);
      const MsTyTable *types = &body->program->types;
      for (size_t i = 0; i < matched->count; i++) {
        const MsTy param = ms_ty_params(types, sig)[i].ty;
        const MsExpr *value = matched->slot[i] >= 0 ? call->u.call.args.ptr[matched->slot[i]].value : NULL;
        if (value != NULL && unapplied(body, ms_facts_type(body->facts, value->id))) body_set_type(body, value->id, param);
        if (value != NULL && arg_tys[i] != MS_TY_NONE && ms_ty_unwrap_nullable(types, param) == arg_tys[i]) body_convert(body, value, arg_tys[i], param);
      }
    } else {
      instantiated = false;
      if (instance.conflict != SIZE_MAX) body_report_conflict(body, call, target, &instance, arg_tys, matched, diagnostics_before);
      else (void)body_report_inference_failure(body, call, target, &instance, written, matched, expected, diagnostics_before, &partial);
    }
  }
  MsCall fact = {.node = call->id, .callee = target->ref, .callee_ty = sig, .constructor = target->constructor};
  fact.args = build_args(body, target, call, matched, &fact.arg_count);
  if (instance.args.len != 0) {
    MsTy *copy = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, instance.args.len);
    for (size_t i = 0; i < instance.args.len; i++) copy[i] = instance.args.ptr[i];
    fact.type_args = copy; fact.type_arg_count = (uint32_t)instance.args.len;
  }
  ms_facts_add_call(body->facts, &fact);
  const MsTy result = ms_ty_result(&body->program->types, sig);
  if (!target->c_fn) body_set_type(body, call->u.call.callee->id, sig);
  ms_instance_free(&instance); ms_ty_list_free(&typed);
  return instantiated ? result : partial;
}

static void append_callee_name(const Body *body, MsStrBuild *out, const MsExpr *callee) {
  if (callee->kind == MS_E_NAME) ms_strbuild_append(out, ms_names_span(body->program->names, callee->u.sym));
  else if (callee->kind == MS_E_MEMBER) {
    append_callee_name(body, out, callee->u.member.left);
    if (ms_strbuild_length(out) != 0) ms_strbuild_append_text(out, ".");
    ms_strbuild_append(out, ms_names_span(body->program->names, callee->u.member.name));
  } else if (callee->kind == MS_E_APPLY) append_callee_name(body, out, callee->u.apply.left);
}

MsTy body_call(Body *body, const MsExpr *expr, MsTy expected) {
  Target target = {0};
  MsTy result = MS_TY_NONE;
  const size_t diags_before = body->program->diagnostics.len;
  const MsExpr *callee = expr->u.call.callee;
  if (body_c_array_call(body, expr, &result) || body_array_fill(body, expr, &result)) return result;
  target.name_text = ms_strbuild_new();
  append_callee_name(body, &target.name_text, callee);
  target.name = ms_strbuild_span(&target.name_text);
  target.nargs = expr->u.call.args.len;
  if (resolve_target(body, callee, expected, &target)) {
    if (body_report_optional_some(body, expr, &target)) { target_free(&target); return MS_TY_NONE; }
    body_extend_variadic(body, expr, &target);
    body_deny_opaque_build(body, expr, &target);
    const size_t count = ms_ty_param_count(&body->program->types, target.sig);
    _Static_assert(sizeof(MsTy) == sizeof(int32_t) && _Alignof(MsTy) == _Alignof(int32_t), "one block of 32-bit cells");
    const size_t per_param = count + 1, per_var = target.vars.len + 1;
    int32_t *cells = MS_ARENA_NEW_ARRAY(&body->program->arena, int32_t, 2 * per_param + 2 * per_var + (expr->u.call.args.len + 1 + 3) / 4);
    Matched matched = {.slot = cells, .state = (uint8_t *)(cells + 2 * per_param + 2 * per_var), .count = count};
    MsTy *arg_tys = (MsTy *)(cells + per_param), *bound = (MsTy *)(cells + 2 * per_param);
    for (size_t i = 0; i < target.vars.len; i++) bound[i] = i < target.explicit_args.len ? target.explicit_args.ptr[i] : MS_TY_NONE;
    for (size_t i = 0; i < count; i++) matched.slot[i] = -1;
    match_args(body, &target, expr, &matched);
    MsTy hint[16] = {0};
    result_hint(body, &target, expected, hint);
    target.journal = body->typed.len; target.calls_mark = body->facts->calls.len;
    type_args(body, &target, expr, &matched, arg_tys, bound, hint);
    MsTy *shown = bound + per_var;
    for (size_t i = 0; i < target.vars.len; i++) shown[i] = bound[i] != MS_TY_NONE || i >= 16 ? bound[i] : hint[i];
    matched.bound = shown;
    body_report_arguments(body, &target, expr, &matched);
    result = finish_call(body, expr, &target, arg_tys, &matched, expected, diags_before);
    body_check_c_call(body, expr, target.ref, result, arg_tys, matched.count, matched.bound, target.vars.len);
    if (target.constructor && expected != MS_TY_NONE && body->program->diagnostics.len > diags_before && result != MS_TY_NONE &&
        ms_ty_is(&body->program->types, result, MS_BUILTIN_Result) && !ms_ty_has_variable(&body->program->types, expected)) {
      const MsTy unwrapped = ms_ty_unwrap_nullable(&body->program->types, expected);
      const MsTy plain = unwrapped != MS_TY_NONE ? unwrapped : expected;
      if (ms_ty_is(&body->program->types, plain, MS_BUILTIN_Result)) result = plain;
    }
  } else if (!body_report_call_fallback(body, expr, &target)) {
    const bool quiet = body->quiet, reported = body->program->diagnostics.len != diags_before;
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *value = expr->u.call.args.ptr[i].value;
      body->quiet = quiet || reported || !(value->kind == MS_E_LAMBDA && callee->kind == MS_E_MEMBER);
      (void)body_expr(body, value, MS_TY_NONE);
    }
    body->quiet = quiet;
  }
  target_free(&target);
  return result;
}
