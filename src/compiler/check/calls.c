/* compiler/check/calls.c: call target resolution, generic instantiation, argument typing, and call facts. */
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"

static void target_free(Target *t) {
  ms_ty_list_free(&t->vars); ms_ty_list_free(&t->explicit_args);
  ms_ty_list_free(&t->outer_vars); ms_ty_list_free(&t->outer_args); ms_strbuild_free(&t->name_text);
}
static MsTy call_fn_ty(Body *b, const MsTyParamList *p, MsTy res, bool ref) { return ms_ty_function(&b->program->types, b->program->names, p->ptr, (uint32_t)p->len, res, ref); }
static void copy_vars(Target *t, const MsTy *vars, size_t n) { for (size_t i = 0; i < n; i++) ms_ty_list_push(&t->vars, vars[i]); }
static bool ty_in(const MsTy *vars, size_t n, MsTy ty) { for (size_t i = 0; i < n; i++) if (vars[i] == ty) return true; return false; }

static void constructor_target(Body *body, Target *t, MsTy owner, const MsTyParamList *fields) {
  t->constructor = true; t->nominal = owner; t->sig = call_fn_ty(body, fields, owner, false);
  const MsDef *def = body_def(body, owner);
  if (def != NULL) copy_vars(t, def->variables.ptr, def->variables.len);
}

static bool symbol_target(Body *body, const MsSymbol *sym, Target *t) {
  t->ref = body_symbol_ref(body, sym);
  if (sym->kind == MS_SYMBOL_TYPE) {
    const MsDef *def = body_def(body, sym->ty); const MsTyKind kind = ms_ty_kind(&body->program->types, sym->ty);
    if (def != NULL && kind == MS_TY_CONTRACT) t->nominal = sym->ty;
    if (def == NULL || (kind != MS_TY_TYPE && kind != MS_TY_NATIVE)) return false;
    MsTyParamList values = {0};
    if (ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Set) && def->variables.len == 1) {
      ms_ty_param_list_push(&values, (MsTyParam){.name = ms_check_intern(body->program, "values"), .ty = body_std_type(body, "List", def->variables.ptr, 1), .flags = MS_PARAM_LIFTED});
    } else if (ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_List) && def->variables.len == 1) {
      const MsTy u64 = body_primitive(body, MS_BUILTIN_UInt64);
      ms_ty_param_list_push(&values, (MsTyParam){.name = ms_check_intern(body->program, "reserve"), .ty = body_std_type(body, "Nullable", &u64, 1), .flags = MS_PARAM_LIFTED});
    }
    const bool synthetic = values.len != 0 ||
                           ((ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Bytes) ||
                             ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Map)) &&
                            sym->module != body->module);
    constructor_target(body, t, sym->ty, synthetic ? &values : &def->fields);
    ms_ty_param_list_free(&values); t->builtin = kind == MS_TY_NATIVE || synthetic;
    if (!synthetic && sym->decl != NULL && sym->decl->kind == MS_D_TYPE) { t->ast = &sym->decl->u.type.fields; t->ast_module = sym->module; }
    return true;
  }
  if (sym->ty == MS_TY_NONE || ms_ty_kind(&body->program->types, sym->ty) != MS_TY_FUNCTION) return false;
  t->sig = sym->ty; const MsSpan w = ms_check_span(body->program, sym->name);
  t->constructor = !ms_check_is_user_module(body->program, sym->module) && (ms_span_is_text(w, "ok") || ms_span_is_text(w, "error") || ms_span_is_text(w, "some"));
  copy_vars(t, body->program->symbol_vars.ptr + sym->var_at, sym->var_count);
  if (sym->decl != NULL && sym->decl->kind == MS_D_FN) { t->ast = &sym->decl->u.fn.params; t->ast_module = sym->module; }
  return true;
}

static bool case_target(Body *body, const MsExpr *callee, MsName name, MsTy owner, Target *t) {
  uint32_t index = 0; const MsTyCase *kase = body_case_of(body, owner, name, &index);
  if (kase == NULL) { body_report_unknown_case(body, callee->pos, name, owner, true); return false; }
  t->ref = (MsRef){.kind = MS_REF_CASE, .index = index, .owner = owner};
  constructor_target(body, t, owner, &kase->fields);
  const MsSymbol *home = &body->program->symbols.ptr[body_def(body, owner)->symbol];
  if (home->decl != NULL && home->decl->kind == MS_D_ENUM && index < home->decl->u.enumeration.cases.len) { t->ast = &home->decl->u.enumeration.cases.ptr[index]->fields; t->ast_module = home->module; }
  body_set_ref(body, callee->id, t->ref);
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
  const MsTy recv = body_quiet_expr(body, value->u.member.left, MS_TY_NONE);
  MsMethodMatchList found = {0}; const MsParams *ast = NULL;
  if (recv != MS_TY_NONE) ms_check_find_method(body->program, recv, value->u.member.name, &found);
  const MsTy bound_ty = found.len == 1 ? body_bound_method_type(body, &found.ptr[0], recv) : MS_TY_NONE;
  if (found.len == 1 && (ty == MS_TY_NONE || bound_ty == ty)) {
    if (!names_only && found.ptr[0].entry != NULL) { ast = &found.ptr[0].entry->source->func.params; if (module != NULL) *module = found.ptr[0].entry->module; }
    else if (found.ptr[0].entry == NULL && found.ptr[0].operation != NULL && (names_only || !found.ptr[0].native)) {
      const MsMethod *decl = ms_check_operation_declaration(body->program, found.ptr[0].contract, found.ptr[0].operation);
      const MsDef *home = found.ptr[0].contract != MS_TY_NONE ? body_def(body, found.ptr[0].contract) : NULL;
      if (decl != NULL && (names_only || (home != NULL && home->symbol != 0))) {
        ast = &decl->func.params;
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
  if (m->kind != MS_E_MEMBER || !ms_check_name_is(body->program, m->u.member.name, "ok_or")) return false;
  const MsTy recv = body_quiet_expr(body, m->u.member.left, MS_TY_NONE);
  return recv != MS_TY_NONE && ms_ty_is(&body->program->types, recv, MS_BUILTIN_Nullable);
}

MsTy body_lifted_function(Body *body, const MsExpr *value, MsTy ty) {
  const MsTyTable *t = &body->program->types; uint32_t module = 0;
  const MsParams *ast = value->kind == MS_E_LAMBDA ? NULL : body_function_params(body, value, ty, &module);
  if (ast == NULL) return ty;
  MsTyParamList params = {0}; bool lifted = false, lifted_hold = false;
  for (size_t i = 0; i < ms_ty_param_count(t, ty); i++) {
    MsTyParam p = ms_ty_params(t, ty)[i];
    const bool miss = i == 0 && ms_ty_kind(t, p.ty) == MS_TY_TYPE && ms_check_name_is(body->program, ms_ty_row(t, p.ty)->name, "Error") && is_ok_or_value(body, value);
    if (miss || (i < ast->len && body_param_omittable(body, ast->ptr[i]))) {
      p.flags |= MS_PARAM_LIFTED; lifted = true;
      if ((p.flags & MS_PARAM_HOLD) != 0) lifted_hold = true;
    }
    ms_ty_param_list_push(&params, p);
  }
  const MsTy res = lifted ? call_fn_ty(body, &params, ms_ty_result(t, ty), ms_ty_result_ref(t, ty) && !lifted_hold) : ty;
  ms_ty_param_list_free(&params);
  return res;
}

static MsTy call_signature(Body *body, const MsExpr *callee, MsTy ty, bool *c_fn) {
  const MsTyTable *t = &body->program->types;
  if (ty == MS_TY_NONE || !ms_ty_is(t, ty, MS_BUILTIN_CFn) || ms_ty_arg_count(t, ty) != 1) return ty;
  const MsTy sig = ms_ty_args(t, ty)[0]; *c_fn = true;
  if (ms_ty_kind(t, sig) == MS_TY_FUNCTION) body_check_c_signature(body, callee->pos, "CFn", sig);
  return sig;
}

static bool set_constructor_target(Body *body, MsTy self_ty, Target *t) {
  MsTyTable *types = &body->program->types;
  const MsTyVariable *var = ms_ty_kind(types, self_ty) == MS_TY_VARIABLE ? ms_ty_variable(types, self_ty) : NULL;
  for (size_t at = 0; var != NULL && at < var->bounds.len; at++) {
    const MsTy set = var->bounds.ptr[at];
    if (!ms_ty_is(types, set, MS_BUILTIN_TypeSet) || ms_ty_arg_count(types, set) == 0) continue;
    const MsDef *first = NULL;
    bool all_match = true;
    for (uint32_t m = 0; m < ms_ty_arg_count(types, set) && all_match; m++) {
      const MsTy member = ms_ty_args(types, set)[m];
      const MsDef *def = ms_ty_kind(types, member) == MS_TY_TYPE && ms_ty_builtin(types, member) == MS_BUILTIN_NONE
                             ? body_def(body, member)
                             : NULL;
      if (def == NULL) { all_match = false; break; }
      if (m == 0) { first = def; continue; }
      if (def->fields.len != first->fields.len) { all_match = false; break; }
      for (size_t f = 0; f < first->fields.len; f++) {
        if (def->fields.ptr[f].name != first->fields.ptr[f].name || def->fields.ptr[f].ty != first->fields.ptr[f].ty) {
          all_match = false;
          break;
        }
      }
    }
    if (all_match && first != NULL) {
      constructor_target(body, t, self_ty, &first->fields);
      const MsSymbol *sym = first->symbol != 0 ? &body->program->symbols.ptr[first->symbol] : NULL;
      if (sym != NULL && sym->decl != NULL && sym->decl->kind == MS_D_TYPE) {
        t->ast = &sym->decl->u.type.fields;
        t->ast_module = sym->module;
      }
      return true;
    }
  }
  return false;
}

static bool name_target(Body *body, const MsExpr *callee, MsTy expected, Target *t) {
  const MsLocal *local = body_find_local(body, callee->u.sym);
  if (local != NULL) {
    t->ref = body_local_ref(body, local); body_set_ref(body, callee->id, t->ref);
    const MsTy shown = local->narrowed != MS_TY_NONE ? local->narrowed : local->ty;
    body_set_type(body, callee->id, shown); body_note_narrowing(body, callee, shown);
    t->sig = call_signature(body, callee, shown, &t->c_fn);
    t->ast = local->fn_params; t->names = local->fn_names; t->ast_module = local->fn_module;
    return t->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, t->sig) == MS_TY_FUNCTION;
  }
  const MsSymbol *sym = body_find_symbol(body, callee->u.sym);
  if (sym == NULL && body->resolver.self != MS_TY_NONE && ms_check_name_is(body->program, callee->u.sym, "Self")) {
    if (set_constructor_target(body, body->resolver.self, t)) return true;
    const MsDef *home = body_def(body, body->resolver.self);
    sym = home != NULL && ms_ty_kind(&body->program->types, body->resolver.self) == MS_TY_TYPE &&
                  ms_ty_builtin(&body->program->types, body->resolver.self) == MS_BUILTIN_NONE
              ? &body->program->symbols.ptr[home->symbol]
              : NULL;
    if (sym == NULL) {
      if (!body->quiet) body_reportf(body, callee->pos, MS_CHECK_TYPE, "Self cannot be constructed directly here; construct a concrete type or enum case instead");
      return false;
    }
  }
  if (sym != NULL) { body_set_ref(body, callee->id, body_symbol_ref(body, sym)); if (sym->kind == MS_SYMBOL_TYPE) { body_check_c_construct(body, callee->pos, sym->ty); body_check_meta_construct(body, callee->pos, sym->ty); } return symbol_target(body, sym, t); }
  MsTy owner = MS_TY_NONE; uint32_t index = 0;
  if (body_find_case(body, callee->u.sym, expected, &callee->pos, &owner, &index)) return case_target(body, callee, callee->u.sym, owner, t);
  body_report_unknown_binding(body, callee->pos, callee->u.sym, true);
  return false;
}

static bool fits_arguments(const Body *body, const MsMethodMatch *match, size_t nargs) {
  const size_t total = ms_ty_param_count(&body->program->types, match->ty); size_t req = 0;
  const MsParams *ast = match->entry != NULL ? &match->entry->source->func.params : NULL;
  if (ast == NULL && match->operation != NULL) {
    const MsMethod *decl = ms_check_operation_declaration(body->program, match->contract, match->operation);
    if (decl != NULL) ast = &decl->func.params;
  }
  for (size_t at = 0; at < total; at++) {
    const MsTyParam *p = &ms_ty_params(&body->program->types, match->ty)[at];
    const bool def = (p->flags & MS_PARAM_LIFTED) != 0 || (ast != NULL ? at < ast->len && body_param_omittable(body, ast->ptr[at]) : ms_ty_is(&body->program->types, p->ty, MS_BUILTIN_Nullable));
    if (!def) req++;
  }
  return nargs >= req && nargs <= total;
}

static bool method_target(Body *body, const MsExpr *callee, MsTy recv, Target *t) {
  MsMethodMatchList found = {0};
  const MsName called = ms_check_name_is(body->program, callee->u.member.name, MS_INDEX_SET)
                            ? ms_check_intern(body->program, ms_ty_is(&body->program->types, recv, MS_BUILTIN_Map) ? "add" : "set")
                            : callee->u.member.name;
  ms_check_find_method(body->program, recv, called, &found);
  size_t fitting = 0; const MsMethodMatch *match = found.len != 0 ? &found.ptr[0] : NULL;
  for (size_t i = 0; i < found.len; i++) if (fits_arguments(body, &found.ptr[i], t->nargs) && fitting++ == 0) match = &found.ptr[i];
  if (found.len != 0 && fitting >= 2) {
    if (!body->quiet) body_reportf(body, callee->pos, MS_CHECK_RESOLUTION, "ambiguous member %N on %T; more than one method provides it", callee->u.member.name, recv);
    ms_method_match_list_free(&found); body_set_ref(body, callee->id, t->ref); return false;
  }
  const bool ok = found.len != 0;
  if (ok) {
    t->sig = match->ty; t->receiver = callee->u.member.left; t->ref = body_method_ref(match, recv);
    body_check_ptr_access(body, callee, recv);
    if (match->entry != NULL) {
      t->ast = &match->entry->source->func.params; t->ast_module = match->entry->module;
      t->receiver_flags = (uint8_t)((match->entry->source->mutating ? MS_PARAM_VAR : 0) | (match->entry->source->consuming ? MS_PARAM_MOVE : 0) | (match->entry->source->holding ? MS_PARAM_HOLD : 0));
      const size_t shared = match->entry->shared, rest = match->entry->variables.len - shared;
      if (rest != 0) copy_vars(t, match->entry->variables.ptr + shared, rest);
      for (size_t at = 0; at < shared && at < ms_ty_arg_count(&body->program->types, recv); at++) { ms_ty_list_push(&t->outer_vars, match->entry->variables.ptr[at]); ms_ty_list_push(&t->outer_args, ms_ty_args(&body->program->types, recv)[at]); }
    } else if (match->operation != NULL) {
      const MsMethod *decl = ms_check_operation_declaration(body->program, match->contract, match->operation);
      t->receiver_flags = decl == NULL ? 0 : (uint8_t)((decl->mutating ? MS_PARAM_VAR : 0) | (decl->consuming ? MS_PARAM_MOVE : 0) | (decl->holding ? MS_PARAM_HOLD : 0));
      copy_vars(t, match->operation->variables.ptr, match->operation->variables.len);
      const MsDef *home = match->contract != MS_TY_NONE ? body_def(body, match->contract) : NULL;
      for (size_t at = 0; home != NULL && at < home->variables.len && at < ms_ty_arg_count(&body->program->types, match->contract); at++) { ms_ty_list_push(&t->outer_vars, home->variables.ptr[at]); ms_ty_list_push(&t->outer_args, ms_ty_args(&body->program->types, match->contract)[at]); }
      if (decl != NULL) { t->names = &decl->func.params; if (!match->native && home != NULL && home->symbol != 0) { t->ast = &decl->func.params; t->ast_module = body->program->symbols.ptr[home->symbol].module; } }
    }
  }
  ms_method_match_list_free(&found);
  if (!ok) body_report_unknown_member(body, callee, recv);
  body_set_ref(body, callee->id, t->ref);
  return ok;
}

static bool plain_literal(const MsExpr *e) {
  if (e->kind == MS_E_NUMBER || (e->kind == MS_E_UNARY && e->op == MS_U_NEG)) return (e->kind == MS_E_NUMBER ? e : e->u.bin.left)->kind == MS_E_NUMBER;
  for (uint32_t i = 0; e->kind == MS_E_LIST && i < e->u.list.len; i++) if (!plain_literal(e->u.list.ptr[i])) return false;
  return e->kind == MS_E_LIST;
}

static MsTy receiver_type(Body *body, const MsExpr *callee, MsTy expected) {
  const MsTyTable *t = &body->program->types; const MsExpr *left = callee->u.member.left;
  if (expected == MS_TY_NONE || !plain_literal(left)) return body_expr(body, left, MS_TY_NONE);
  expected = ms_ty_unref(t, expected); const MsTy inner = ms_ty_unwrap_nullable(t, expected);
  if (inner != MS_TY_NONE) expected = inner;
  MsMethodMatchList found = {0};
  if (!ms_ty_is_invalid(t, expected)) ms_check_find_method(body->program, expected, callee->u.member.name, &found);
  bool adopts = found.len == 1 && ms_ty_result(t, found.ptr[0].ty) == expected;
  ms_method_match_list_free(&found);
  if (adopts) adopts = body_quiet_expr(body, left, expected) == expected;
  return body_expr(body, left, adopts ? expected : MS_TY_NONE);
}

static bool member_target(Body *body, const MsExpr *callee, MsTy expected, Target *t) {
  const MsExpr *left = callee->u.member.left; const MsSymbol *ns_sym = NULL;
  if (body_find_namespace_member(body, left, callee->u.member.name, callee->pos, true, &ns_sym)) {
    if (ns_sym == NULL) return false;
    body_set_ref(body, callee->id, body_symbol_ref(body, ns_sym));
    if (ns_sym->kind == MS_SYMBOL_TYPE) { body_check_c_construct(body, callee->pos, ns_sym->ty); body_check_meta_construct(body, callee->pos, ns_sym->ty); }
    return symbol_target(body, ns_sym, t);
  }
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) && left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left; const MsSymbol *sym = NULL; bool from_ns = false;
  if (named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL) sym = body_find_symbol(body, named->u.sym);
  else if (named->kind == MS_E_MEMBER) from_ns = body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &sym);
  if (sym != NULL && sym->kind == MS_SYMBOL_TYPE) {
    if (ms_ty_is(&body->program->types, sym->ty, MS_BUILTIN_Result) && body_report_type_member(body, callee->pos, sym->ty, callee->u.member.name, true)) return false;
    if (applied) { body_set_ref(body, named->id, body_symbol_ref(body, sym)); if (!body_resolve_head_args(body, left, sym, &t->explicit_args)) return false; }
    body_set_ref(body, left->id, body_symbol_ref(body, sym)); body_set_type(body, left->id, sym->ty);
    body_check_meta_construct(body, callee->pos, sym->ty);
    return !body_report_type_member(body, callee->pos, sym->ty, callee->u.member.name, true) && case_target(body, callee, callee->u.member.name, sym->ty, t);
  }
  if (!applied && !from_ns && named->kind == MS_E_NAME && body_find_local(body, named->u.sym) == NULL && sym == NULL && body_report_primitive_member(body, left, callee->pos, callee->u.member.name, true)) return false;
  const MsTy recv = receiver_type(body, callee, expected); MsTy field = MS_TY_NONE; uint32_t index = 0;
  if (body_field(body, recv, callee->u.member.name, &field, &index)) {
    t->sig = field; t->ref = (MsRef){.kind = MS_REF_FIELD, .index = index, .owner = recv};
    body_set_ref(body, callee->id, t->ref);
    return ms_ty_kind(&body->program->types, field) == MS_TY_FUNCTION;
  }
  return method_target(body, callee, recv, t);
}

static bool is_type_apply(Body *body, const MsExpr *callee) {
  if (callee->kind != MS_E_APPLY) return false;
  const MsExpr *left = callee->u.apply.left;
  if (callee->u.apply.value != NULL && left->kind == MS_E_MEMBER) {
    const MsSymbol *ns_sym = NULL;
    if (body_find_namespace_member(body, left->u.member.left, left->u.member.name, left->pos, false, &ns_sym)) return ns_sym != NULL;
    const MsTy recv = body_quiet_expr(body, left->u.member.left, MS_TY_NONE); MsTy field = MS_TY_NONE; uint32_t at = 0; MsMethodMatchList found = {0};
    if (recv != MS_TY_NONE && !body_field(body, recv, left->u.member.name, &field, &at)) ms_check_find_method(body->program, recv, left->u.member.name, &found);
    const bool method = found.len != 0; ms_method_match_list_free(&found); return method;
  }
  return callee->u.apply.value == NULL || (left->kind == MS_E_NAME && body_find_local(body, left->u.sym) == NULL && body_find_symbol(body, left->u.sym) != NULL);
}

static bool resolve_target(Body *body, const MsExpr *callee, MsTy expected, Target *t) {
  if (is_type_apply(body, callee)) {
    body_resolve_type_args(body, callee->u.apply.types.ptr, callee->u.apply.types.len, &t->explicit_args);
    const bool ok = resolve_target(body, callee->u.apply.left, expected, t);
    body_set_type(body, callee->id, t->sig); return ok;
  }
  if (callee->kind == MS_E_NAME) return name_target(body, callee, expected, t);
  if (callee->kind == MS_E_MEMBER) return member_target(body, callee, expected, t);
  t->sig = call_signature(body, callee, body_expr(body, callee, MS_TY_NONE), &t->c_fn); t->ref = (MsRef){0};
  return t->sig != MS_TY_NONE && ms_ty_kind(&body->program->types, t->sig) == MS_TY_FUNCTION;
}

/* ---- generic instantiation ---- */

void ms_instance_free(MsInstance *in) { ms_ty_list_free(&in->args); ms_ty_list_free(&in->unbound); ms_string_release(&in->message); *in = (MsInstance){.message = ms_string_empty(), .conflict = SIZE_MAX}; }
static bool fail_instance(MsInstance *out, MsCode code, MsStrBuild *text) { out->message = ms_strbuild_finish(text); out->code = code; return false; }

static bool unify_commit(const MsTyTable *t, MsTy pat, MsTy act, const MsTy *vars, size_t n, MsTy *bound) {
  MsTy stack[16]; MsTyList heap = {0}; MsTy *trial = n <= 16 ? stack : NULL;
  if (trial == NULL) { for (size_t i = 0; i < n; i++) ms_ty_list_push(&heap, bound[i]); trial = heap.ptr; }
  else for (size_t i = 0; i < n; i++) trial[i] = bound[i];
  const bool ok = ms_check_unify(t, pat, act, vars, n, trial);
  for (size_t i = 0; ok && i < n; i++) bound[i] = trial[i];
  ms_ty_list_free(&heap);
  return ok;
}

static bool unify_argument(const MsTyTable *t, MsTy pat, MsTy act, const MsTy *vars, size_t n, MsTy *bound, bool is_var) {
  if (unify_commit(t, pat, act, vars, n, bound)) return true;
  if (is_var) return false;
  const MsTy inner = ms_ty_unwrap_nullable(t, pat);
  return inner != MS_TY_NONE && unify_commit(t, inner, act, vars, n, bound);
}

static bool ty_mentions_var(const MsTyTable *t, MsTy ty, MsTy var) {
  if (!ms_ty_has_variable(t, ty)) return false;
  if (ty == var) return true;
  for (size_t i = 0; i < ms_ty_arg_count(t, ty); i++) if (ty_mentions_var(t, ms_ty_args(t, ty)[i], var)) return true;
  for (size_t i = 0; i < ms_ty_param_count(t, ty); i++) if (ty_mentions_var(t, ms_ty_params(t, ty)[i].ty, var)) return true;
  return ms_ty_kind(t, ty) == MS_TY_FUNCTION && ty_mentions_var(t, ms_ty_result(t, ty), var);
}

static bool var_param_mentions(const MsTyTable *t, MsTy callee, size_t nparams, MsTy var) {
  for (size_t i = 0; i < nparams; i++)
    if ((ms_ty_params(t, callee)[i].flags & MS_PARAM_VAR) != 0 && ty_mentions_var(t, ms_ty_params(t, callee)[i].ty, var)) return true;
  return false;
}

static bool instantiate(MsCheckProgram *program, MsTy callee, const MsTy *vars, size_t nvars, const MsTy *outer_vars, const MsTy *outer_args, size_t nouter, MsSpan name, const MsTy *expl, size_t nexpl, const MsTy *arg_tys, size_t nargs, const size_t *order, MsTy expected_res, MsInstance *out) {
  MsTyTable *t = &program->types;
  *out = (MsInstance){.ty = callee, .message = ms_string_empty(), .conflict = SIZE_MAX};
  if (nexpl > nvars) {
    MsStrBuild text = ms_strbuild_new();
    if (nvars == 0) ms_check_appendf(program, &text, "nongeneric function cannot take type arguments; remove the [...] after %S", name);
    else ms_check_appendf(program, &text, "generic arity mismatch; expected %zu type arguments, found %zu", nvars, nexpl);
    return fail_instance(out, nvars == 0 ? MS_CHECK_TYPE : MS_CODE(3080, 0), &text);
  }
  MsTy *bound = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nvars + 1), *from_args = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nvars + 1), *fresh = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nvars + 1);
  for (size_t i = 0; i < nexpl; i++) bound[i] = ms_ty_is_invalid(t, expl[i]) ? MS_TY_NONE : expl[i];
  const size_t nparams = ms_ty_param_count(t, callee);
  for (size_t pos = 0; pos < nargs && pos < nparams && nvars > 0; pos++) {
    const size_t idx = order != NULL ? order[pos] : pos;
    const MsTyParam *pp = &ms_ty_params(t, callee)[idx];
    const MsTy pat = pp->ty, act = arg_tys[idx];
    const bool is_var = (pp->flags & MS_PARAM_VAR) != 0;
    if (act == MS_TY_NONE || ms_ty_is_invalid(t, act) || !ms_ty_has_variable(t, pat) || unify_argument(t, pat, act, vars, nvars, bound, is_var)) continue;
    for (size_t at = 0; at < nvars; at++) fresh[at] = MS_TY_NONE;
    bool alone = unify_argument(t, pat, act, vars, nvars, fresh, is_var);
    if (!alone && ms_ty_kind(t, act) == MS_TY_FUNCTION && ms_ty_has_invalid(t, act)) {
      for (size_t at = 0; at < nvars; at++) fresh[at] = MS_TY_NONE;
      alone = !ms_check_unify_ext(t, pat, act, vars, nvars, fresh, true);
    }
    if (alone) {
      MsStrBuild text = ms_strbuild_new();
      ms_strbuild_append_text(&text, "conflicting generic inference; arguments imply different types for one type parameter, so make them the same type or give type arguments explicitly, e.g. f[Int](...)");
      out->conflict = idx;
      for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&out->args, bound[i]);
      return fail_instance(out, MS_CODE(3080, 0), &text);
    }
  }
  const MsTy result = ms_ty_result(t, callee);
  if (expected_res != MS_TY_NONE && ms_ty_is(t, expected_res, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, expected_res) == 1 && ms_ty_kind(t, result) != MS_TY_VARIABLE && !ms_ty_is(t, result, MS_BUILTIN_Nullable)) expected_res = ms_ty_args(t, expected_res)[0];
  for (size_t at = 0; at < nvars; at++) from_args[at] = bound[at];
  if (expected_res != MS_TY_NONE && !ms_ty_is_invalid(t, expected_res) && nvars > 0 && ms_ty_has_variable(t, result) && !unify_commit(t, result, expected_res, vars, nvars, bound)) {
    const size_t parts = ms_ty_arg_count(t, result);
    for (size_t part = 0; ms_ty_row(t, result)->id == ms_ty_row(t, expected_res)->id && parts == ms_ty_arg_count(t, expected_res) && part < parts; part++) {
      const MsTy pat = ms_ty_args(t, result)[part], wanted = ms_ty_args(t, expected_res)[part];
      for (size_t at = 0; at < nvars; at++) {
        if (vars[at] == pat && bound[at] != MS_TY_NONE && !var_param_mentions(t, callee, nparams, vars[at]) &&
            ((ms_ty_is(t, wanted, MS_BUILTIN_Nullable) && ms_ty_arg_count(t, wanted) == 1 && ms_ty_args(t, wanted)[0] == bound[at]) ||
             (ms_ty_kind(t, wanted) == MS_TY_CONTRACT && ms_ty_kind(t, bound[at]) != MS_TY_CONTRACT && ms_check_implements(program, bound[at], wanted)))) bound[at] = wanted;
      }
      (void)unify_commit(t, pat, wanted, vars, nvars, bound);
    }
  }
  for (size_t at = 0; at < nexpl; at++) if (from_args[at] != MS_TY_NONE) bound[at] = from_args[at];
  for (size_t at = 0; at < nvars; at++) {
    const MsTyVariable *rec = ms_ty_variable(t, vars[at]);
    if (from_args[at] == MS_TY_NONE && bound[at] != MS_TY_NONE && rec != NULL && rec->default_ty != MS_TY_NONE && ms_ty_kind(t, bound[at]) == MS_TY_VARIABLE && !ty_in(vars, nvars, bound[at])) bound[at] = MS_TY_NONE;
  }
  for (size_t i = 0; i < nvars; i++) {
    const MsTyVariable *rec = ms_ty_variable(t, vars[i]);
    if (bound[i] != MS_TY_NONE || rec == NULL || rec->default_ty == MS_TY_NONE) continue;
    MsTy *kv = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nouter + nvars + 1);
    MsTy *ka = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nouter + nvars + 1);
    size_t nk = 0;
    for (size_t at = 0; at < nouter; at++) { kv[nk] = outer_vars[at]; ka[nk++] = outer_args[at]; }
    for (size_t at = 0; at < nvars; at++) if (bound[at] != MS_TY_NONE) { kv[nk] = vars[at]; ka[nk++] = bound[at]; }
    bound[i] = ms_ty_subst(t, rec->default_ty, kv, ka, nk);
  }
  for (size_t i = 0; i < nvars; i++) if (bound[i] == MS_TY_NONE) { ms_check_missing_message(program, name, vars, nvars, bound, out); return false; }
  if (nouter != 0) for (size_t i = 0; i < nvars; i++) bound[i] = ms_ty_subst(t, bound[i], outer_vars, outer_args, nouter);
  const MsTy *bv = vars, *ba = bound;
  size_t nb = nvars;
  if (nouter != 0) {
    MsTy *cv = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nouter + nvars + 1);
    MsTy *ca = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, nouter + nvars + 1);
    for (size_t at = 0; at < nouter; at++) { cv[at] = outer_vars[at]; ca[at] = outer_args[at]; }
    for (size_t at = 0; at < nvars; at++) { cv[nouter + at] = vars[at]; ca[nouter + at] = bound[at]; }
    bv = cv; ba = ca; nb = nouter + nvars;
  }
  for (size_t i = 0; i < nvars; i++) {
    MsString why = ms_string_empty();
    if (!ms_check_bounds_hold_with(program, vars[i], bound[i], bv, ba, nb, i < nexpl ? "use a type that implements it" : "pass a type that already implements it", &why, &out->code)) { out->message = why; return false; }
  }
  for (size_t i = 0; i < nvars; i++) ms_ty_list_push(&out->args, bound[i]);
  out->ty = ms_ty_subst(t, callee, vars, bound, nvars);
  return true;
}

/* ---- argument matching, typing, and call fact recording ---- */

bool body_mentions_vars(const MsTyTable *t, MsTy ty, const MsTyList *vars) {
  if (!ms_ty_has_variable(t, ty)) return false;
  if (ty_in(vars->ptr, vars->len, ty)) return true;
  for (size_t i = 0; i < ms_ty_arg_count(t, ty); i++) if (body_mentions_vars(t, ms_ty_args(t, ty)[i], vars)) return true;
  for (size_t i = 0; i < ms_ty_param_count(t, ty); i++) if (body_mentions_vars(t, ms_ty_params(t, ty)[i].ty, vars)) return true;
  return ms_ty_kind(t, ty) == MS_TY_FUNCTION && body_mentions_vars(t, ms_ty_result(t, ty), vars);
}

static void fill_known(const Target *t, const MsTy *bound, const MsTy *hint, MsTy known[16]) { for (size_t at = 0; at < t->vars.len && at < 16; at++) known[at] = bound[at] != MS_TY_NONE ? bound[at] : hint[at]; }

static void match_args(const Body *body, const Target *t, const MsExpr *call, Matched *m) {
  const size_t nparams = ms_ty_param_count(&body->program->types, t->sig); size_t cursor = 0;
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at];
    if (arg->has_name) {
      size_t idx = 0; bool found = false;
      for (size_t p = 0; p < nparams; p++) if (target_param_name(body, t, p) == arg->name) { idx = p; found = !target_positional(body, t, p); break; }
      m->state[at] = !found ? ARG_UNKNOWN : m->slot[idx] >= 0 ? ARG_DUPLICATE : ARG_MATCHED;
      if (m->state[at] == ARG_MATCHED) m->slot[idx] = (int32_t)at;
      continue;
    }
    while (cursor < nparams && m->slot[cursor] >= 0) cursor++;
    if (t->nominal != MS_TY_NONE && ms_ty_is(&body->program->types, t->nominal, MS_BUILTIN_List)) cursor = nparams;
    m->state[at] = cursor < nparams ? ARG_MATCHED : ARG_EXTRA;
    if (cursor < nparams) m->slot[cursor] = (int32_t)at;
  }
}

static bool unapplied(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_arg_count(t, ty) == 0) return false;
  const uint32_t at = ms_ty_row(t, ty)->def; const MsDef *def = at == 0 ? NULL : ms_defs_get(&body->program->defs, at);
  if (def == NULL || def->variables.len != ms_ty_arg_count(t, ty)) return false;
  for (size_t i = 0; i < def->variables.len; i++) if (ms_ty_args(t, ty)[i] != def->variables.ptr[i]) return false;
  return true;
}

static MsTy expected_param(Body *body, const Target *t, MsTy param, const MsTy *bound) {
  size_t known = 0; MsTy vars[16], args[16];
  for (size_t i = 0; i < t->vars.len && i < 16; i++) if (bound[i] != MS_TY_NONE) { vars[known] = t->vars.ptr[i]; args[known++] = bound[i]; }
  return known == 0 ? param : ms_ty_subst(&body->program->types, param, vars, args, known);
}

static void result_hint(Body *body, const Target *tgt, MsTy expected, MsTy *hint) {
  const MsTyTable *t = &body->program->types; const size_t count = tgt->vars.len;
  const MsTy result = tgt->sig == MS_TY_NONE ? MS_TY_NONE : ms_ty_result(t, tgt->sig);
  const MsTy inner = expected != MS_TY_NONE ? ms_ty_unwrap_nullable(t, expected) : MS_TY_NONE;
  if (inner != MS_TY_NONE && result != MS_TY_NONE && !ms_ty_is(t, result, MS_BUILTIN_Nullable)) expected = inner;
  if (body->c_call_arg && expected != MS_TY_NONE && body_is_raw_ptr(t, expected) && ms_ty_is(t, ms_ty_args(t, expected)[0], MS_BUILTIN_Void)) return;
  if (expected == MS_TY_NONE || ms_ty_is_invalid(t, expected) || count == 0 || count > 16 || result == MS_TY_NONE || !ms_ty_has_variable(t, result) || body_has_foreign_variable(body, expected)) return;
  MsTy trial[16] = {0};
  if (ms_check_unify(t, result, expected, tgt->vars.ptr, count, trial)) for (size_t i = 0; i < count; i++) hint[i] = trial[i];
}

static MsTy with_context_modes(Body *body, MsTy param, MsTy arg) {
  const MsTyTable *t = &body->program->types;
  if (arg == MS_TY_NONE || param == MS_TY_NONE || ms_ty_kind(t, arg) != MS_TY_FUNCTION || ms_ty_kind(t, param) != MS_TY_FUNCTION || ms_ty_param_count(t, arg) != ms_ty_param_count(t, param)) return arg;
  MsTyParamList params = {0}; const uint8_t modes = MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD;
  for (size_t i = 0; i < ms_ty_param_count(t, arg); i++) { MsTyParam e = ms_ty_params(t, arg)[i]; if ((e.flags & modes) == 0) e.flags = (uint8_t)(e.flags | (ms_ty_params(t, param)[i].flags & modes)); ms_ty_param_list_push(&params, e); }
  const MsTy adapted = call_fn_ty(body, &params, ms_ty_result(t, arg), ms_ty_result_ref(t, arg));
  ms_ty_param_list_free(&params);
  return adapted;
}

static bool is_empty_literal(const MsExpr *e) { return (e->kind == MS_E_LIST && e->u.list.len == 0) || (e->kind == MS_E_MAP && e->u.map.len == 0); }
static MsTy hint_for(const Target *t, MsTy var, const MsTy *hint) { for (size_t at = 0; at < t->vars.len && at < 16; at++) if (t->vars.ptr[at] == var) return hint[at]; return MS_TY_NONE; }

static bool function_params_open(Body *body, const Target *tgt, MsTy param, const MsTy *bound) {
  const MsTyTable *t = &body->program->types; const MsTy un = ms_ty_unwrap_nullable(t, param);
  if (un != MS_TY_NONE) param = un;
  if (ms_ty_kind(t, param) != MS_TY_FUNCTION) return false;
  const MsTy known = expected_param(body, tgt, param, bound);
  for (size_t at = 0; at < ms_ty_param_count(t, known); at++) if (body_mentions_vars(t, ms_ty_params(t, known)[at].ty, &tgt->vars)) return true;
  return false;
}

static bool subscript_store(const Body *body, const MsExpr *call, const Target *t) {
  return call->u.call.callee->kind == MS_E_MEMBER && t->receiver != NULL && ms_check_name_is(body->program, call->u.call.callee->u.member.name, MS_INDEX_SET) && !ms_ty_is(&body->program->types, ms_facts_type(body->facts, t->receiver->id), MS_BUILTIN_Map);
}

static bool adopts_late(const Target *t, MsTy param, const MsExpr *v) {
  if (v->kind == MS_E_UNARY && v->op == MS_U_NEG) v = v->u.bin.left;
  return v->kind == MS_E_NUMBER && ty_in(t->vars.ptr, t->vars.len, param);
}

static void type_args(Body *body, const Target *tgt, const MsExpr *call, const Matched *matched, MsTy *arg_tys, MsTy *bound, const MsTy *hint) {
  const MsTyTable *t = &body->program->types; const size_t nargs = call->u.call.args.len;
  bool *const typed = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, nargs + 1 + matched->count + 1), *const waited = typed + nargs + 1;
  bool has_lambda = false;
  for (size_t at = 0; at < nargs; at++) {
    has_lambda |= call->u.call.args.ptr[at].value->kind == MS_E_LAMBDA;
    for (size_t slot = 0; slot < matched->count && !has_lambda; slot++) has_lambda = matched->slot[slot] == (int32_t)at && adopts_late(tgt, ms_ty_params(t, tgt->sig)[slot].ty, call->u.call.args.ptr[at].value);
  }
  const size_t rounds = has_lambda ? nargs * (nargs + 1) : nargs;
  for (size_t round = 0; round < rounds; round++) {
    const size_t written = round % nargs, pass = round / nargs; size_t index = 0;
    while (index < matched->count && matched->slot[index] != (int32_t)written) index++;
    if (index == matched->count) continue;
    const MsTyParam *pp = &ms_ty_params(t, tgt->sig)[index];
    const MsTy param = pp->ty; const bool is_var = (pp->flags & MS_PARAM_VAR) != 0;
    const MsArg *arg = &call->u.call.args.ptr[matched->slot[index]];
    const bool lambda = arg->value->kind == MS_E_LAMBDA;
    if ((lambda || adopts_late(tgt, param, arg->value)) != (pass >= 1) || typed[written]) continue;
    if (lambda && pass < nargs && function_params_open(body, tgt, param, bound)) continue;
    typed[written] = true; const Context ctx = {.target = tgt, .index = index};
    MsTy wanted = expected_param(body, tgt, param, bound);
    if (adopts_late(tgt, param, arg->value)) {
      const MsTy inner = ms_ty_unwrap_nullable(t, wanted); const MsBuiltin fixed = ms_ty_builtin(t, inner != MS_TY_NONE ? inner : wanted);
      if (!ms_builtin_is_int(fixed) && !ms_builtin_is_float(fixed)) wanted = param;
    }
    bool open = body_mentions_vars(t, wanted, &tgt->vars), by_hint = false;
    if (open && (!ty_in(tgt->vars.ptr, tgt->vars.len, wanted) || (tgt->constructor && ms_ty_is(t, ms_ty_result(t, tgt->sig), MS_BUILTIN_Result) && hint_for(tgt, wanted, hint) != MS_TY_NONE))) {
      MsTy known[16] = {0}; fill_known(tgt, bound, hint, known);
      wanted = expected_param(body, tgt, param, known); open = body_mentions_vars(t, wanted, &tgt->vars);
      by_hint = !open && ms_ty_kind(t, wanted) == MS_TY_FUNCTION && arg->value->kind == MS_E_NAME;
    }
    const bool lit_or_bare = arg->value->kind == MS_E_LIST || arg->value->kind == MS_E_MAP || ty_in(tgt->vars.ptr, tgt->vars.len, wanted);
    const bool q0 = body->quiet, d0 = body->defer_uninferred, c0 = body->c_call_arg; const uint32_t u0 = body->uninferred; const MsExpr *p0 = body->c_ptr_arg;
    body->quiet = q0 || (open && is_empty_literal(arg->value)); body->defer_uninferred = open;
    body->c_call_arg = body_is_c_call(body, tgt->ref, tgt->c_fn); body->c_ptr_arg = body_c_ptr_arg_root(body, tgt->ref, arg->value, tgt->c_fn);
    const bool position = !open && !by_hint && written == 0 && subscript_store(body, call, tgt) && ms_ty_is(t, wanted, MS_BUILTIN_Int);
    if (position) arg_tys[index] = body_subscript(body, arg->value);
    else if (open || by_hint || (is_var && body_mentions_vars(t, param, &tgt->vars))) arg_tys[index] = body_expr(body, arg->value, lit_or_bare ? MS_TY_NONE : wanted);
    else if (is_var) arg_tys[index] = body_expect_var(body, arg->value, wanted, ctx);
    else arg_tys[index] = body_expect(body, arg->value, wanted, ctx);
    body->c_ptr_arg = p0; body->c_call_arg = c0; body->quiet = q0; body->defer_uninferred = d0; waited[index] = body->uninferred != u0;
    if (!is_var && by_hint && arg_tys[index] != MS_TY_NONE && ms_ty_kind(t, arg_tys[index]) == MS_TY_FUNCTION && ms_ty_param_count(t, arg_tys[index]) == ms_ty_param_count(t, wanted)) body_check_assignable(body, arg->value, arg_tys[index], wanted, ctx);
    if (arg->value->kind == MS_E_LAMBDA) arg_tys[index] = with_context_modes(body, param, unapplied(body, arg_tys[index]) ? MS_TY_NONE : arg_tys[index]);
    else if (unapplied(body, arg_tys[index])) arg_tys[index] = MS_TY_NONE;
    if (tgt->vars.len != 0 && tgt->vars.len <= 16 && arg_tys[index] != MS_TY_NONE && !(open && arg_tys[index] == wanted) && !body_is_none_name(body, arg->value) &&
        !(ms_ty_kind(t, arg_tys[index]) == MS_TY_FUNCTION && unapplied(body, ms_ty_result(t, arg_tys[index]))) && !body_report_callback_arity(body, tgt, arg->value, param, arg_tys[index])) {
      if (!ms_check_unify(t, param, arg_tys[index], tgt->vars.ptr, tgt->vars.len, bound) &&
          !(ms_ty_kind(t, param) == MS_TY_FUNCTION && ms_ty_kind(t, arg_tys[index]) == MS_TY_FUNCTION &&
            ms_check_unify_ext(t, param, arg_tys[index], tgt->vars.ptr, tgt->vars.len, bound, true)))
        (void)body_report_shape_mismatch(body, tgt, arg->value, param, arg_tys[index]);
    }
  }
  for (size_t index = 0; index < matched->count; index++) {
    if (matched->slot[index] < 0) continue;
    const MsTyParam *pp = &ms_ty_params(t, tgt->sig)[index];
    const MsTy param = pp->ty; const bool is_var = (pp->flags & MS_PARAM_VAR) != 0;
    if (!body_mentions_vars(t, param, &tgt->vars)) continue;
    const MsExpr *value = call->u.call.args.ptr[matched->slot[index]].value;
    MsTy known[16] = {0}; fill_known(tgt, bound, hint, known);
    const MsTy final = expected_param(body, tgt, param, known); const bool final_open = body_mentions_vars(t, final, &tgt->vars);
    if (is_empty_literal(value) && final_open && !body->quiet) body_report_empty_literal(body, value);
    if (arg_tys[index] == final && final_open && value->kind == MS_E_MEMBER) body_report_uninferred_case(body, value, final);
    if (waited[index] && final_open) { arg_tys[index] = body_expr(body, value, MS_TY_NONE); continue; }
    if ((arg_tys[index] == MS_TY_NONE || body_has_foreign_variable(body, arg_tys[index])) && !final_open) { const MsTy again = body_quiet_expr(body, value, final); if (again != MS_TY_NONE) arg_tys[index] = again; }
    if (!is_var && arg_tys[index] != MS_TY_NONE && ms_ty_kind(t, final) == MS_TY_FUNCTION && ms_ty_kind(t, arg_tys[index]) == MS_TY_FUNCTION && !final_open) {
      bool mode_diff = ms_ty_param_count(t, final) != ms_ty_param_count(t, arg_tys[index]);
      const uint8_t modes = MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD;
      for (size_t pi = 0; !mode_diff && pi < ms_ty_param_count(t, final); pi++)
        mode_diff = (ms_ty_params(t, final)[pi].flags & modes) != (ms_ty_params(t, arg_tys[index])[pi].flags & modes);
      if (mode_diff) body_check_assignable(body, value, arg_tys[index], final, (Context){.target = tgt, .index = index});
    }
    if (!is_var && arg_tys[index] != MS_TY_NONE) body_convert(body, value, arg_tys[index], final);
  }
}

static bool written_var(const MsTyTable *t, const MsExpr *v, MsTy given, size_t at) {
  return v->kind == MS_E_LAMBDA ? (at < v->u.lambda.params.len && v->u.lambda.params.ptr[at]->is_mutable) : (ms_ty_params(t, given)[at].flags & MS_PARAM_VAR) != 0;
}

static MsCallArg *build_args(Body *body, const Target *tgt, const MsExpr *call, const Matched *matched, uint32_t *count) {
  const MsTyTable *t = &body->program->types; const size_t offset = tgt->receiver != NULL ? 1 : 0;
  MsCallArg *args = MS_ARENA_NEW_ARRAY(&body->program->arena, MsCallArg, matched->count + offset);
  if (offset != 0) args[0] = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, tgt->receiver->id}, .flags = tgt->receiver_flags};
  for (size_t i = 0; offset != 0 && i < matched->count && (args[0].flags & MS_PARAM_VAR) == 0; i++) {
    const MsTy decl = ms_ty_params(t, tgt->sig)[i].ty;
    const MsTy recv = ms_facts_type(body->facts, tgt->receiver->id);
    if (matched->slot[i] < 0 || recv == MS_TY_NONE || ms_ty_kind(t, decl) != MS_TY_FUNCTION) continue;
    const MsExpr *av = call->u.call.args.ptr[matched->slot[i]].value; const MsTy given = ms_facts_type(body->facts, av->id);
    for (size_t at = 0; given != MS_TY_NONE && ms_ty_kind(t, given) == MS_TY_FUNCTION && at < ms_ty_param_count(t, decl) && at < ms_ty_param_count(t, given); at++) {
      const MsTyParam *want = &ms_ty_params(t, decl)[at];
      for (size_t a = 0; (want->flags & MS_PARAM_VAR) != 0 && written_var(t, av, given, at) && a < ms_ty_arg_count(t, recv); a++) if (ms_ty_args(t, recv)[a] == want->ty) args[0].flags |= MS_PARAM_VAR;
    }
  }
  for (size_t i = 0; i < matched->count; i++) {
    const MsTyParam *p = &ms_ty_params(t, tgt->sig)[i]; MsCallArg *out = &args[i + offset];
    out->flags = p->flags & (MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD);
    const MsExpr *def = tgt->ast != NULL && i < tgt->ast->len ? tgt->ast->ptr[i]->def : NULL;
    if (matched->slot[i] >= 0) { const MsArg *arg = &call->u.call.args.ptr[matched->slot[i]]; *out = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, arg->value->id}, .label = arg->has_name ? arg->name : 0, .flags = out->flags}; }
    else if (def != NULL) *out = (MsCallArg){.source = MS_ARG_DEFAULT, .node = {tgt->ast_module, def->id}, .flags = out->flags};
    else out->source = (p->flags & MS_PARAM_LIFTED) != 0 && ms_ty_is(t, p->ty, MS_BUILTIN_Error) ? MS_ARG_MISSING_VALUE : MS_ARG_OMITTED;
  }
  *count = (uint32_t)(matched->count + offset);
  return args;
}

static void settle_typed(Body *body, const Target *tgt, const MsTyList *args) {
  const MsTyTable *t = &body->program->types; MsTy from[16], to[16]; size_t count = 0;
  for (size_t at = 0; at < tgt->vars.len && at < args->len && at < 16; at++) if (!ms_ty_has_invalid(t, args->ptr[at]) && body_has_foreign_variable(body, tgt->vars.ptr[at])) { from[count] = tgt->vars.ptr[at]; to[count++] = args->ptr[at]; }
  for (size_t at = tgt->journal; count != 0 && at < body->typed.len; at++) {
    const MsNode node = body->typed.ptr[at]; const MsTy ty = body->facts->types[node];
    if (ty != MS_TY_NONE && ms_ty_has_variable(t, ty)) body->facts->types[node] = ms_ty_subst(&body->program->types, ty, from, to, count);
  }
  for (size_t at = tgt->calls_mark; count != 0 && at < body->facts->calls.len; at++) {
    MsCall *call = &body->facts->calls.ptr[at]; call->callee_ty = ms_ty_subst(&body->program->types, call->callee_ty, from, to, count);
    if (call->type_arg_count != 0) {
      MsTy *fresh = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, call->type_arg_count);
      for (uint32_t i = 0; i < call->type_arg_count; i++) fresh[i] = ms_ty_subst(&body->program->types, call->type_args[i], from, to, count);
      call->type_args = fresh;
    }
  }
}

static MsTy finish_call(Body *body, const MsExpr *call, Target *tgt, const MsTy *arg_tys, const Matched *matched, MsTy expected, size_t diags_before) {
  MsInstance inst = {0}; MsTy sig = tgt->sig, partial = MS_TY_NONE; bool ok = true; MsTyList typed = {0}; const MsTy *written = arg_tys;
  if (body->program->diagnostics.len > diags_before && body_only_callback_diagnostics(body->program, diags_before)) {
    for (size_t i = 0; i < matched->count; i++) ms_ty_list_push(&typed, ms_ty_has_invalid(&body->program->types, arg_tys[i]) ? MS_TY_NONE : arg_tys[i]);
    arg_tys = typed.ptr;
  }
  if (tgt->vars.len != 0 && typed.len == 0) {
    bool bare = false;
    for (size_t i = 0; i < matched->count; i++) bare |= matched->slot[i] >= 0 && body_is_none_name(body, call->u.call.args.ptr[matched->slot[i]].value);
    for (size_t i = 0; bare && i < matched->count; i++) ms_ty_list_push(&typed, matched->slot[i] >= 0 && body_is_none_name(body, call->u.call.args.ptr[matched->slot[i]].value) ? MS_TY_NONE : arg_tys[i]);
    if (bare) arg_tys = typed.ptr;
  }
  if (tgt->vars.len != 0 || tgt->explicit_args.len != 0) {
    size_t *order = MS_ARENA_NEW_ARRAY(&body->program->arena, size_t, matched->count + 1), ordered = 0;
    for (int32_t s = 0; ordered < matched->count && s < (int32_t)call->u.call.args.len; s++) for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] == s) order[ordered++] = i;
    for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] < 0) order[ordered++] = i;
    if (instantiate(body->program, tgt->sig, tgt->vars.ptr, tgt->vars.len, tgt->outer_vars.ptr, tgt->outer_args.ptr, tgt->outer_vars.len, tgt->name, tgt->explicit_args.ptr, tgt->explicit_args.len, arg_tys, matched->count, order, expected, &inst)) {
      if (tgt->outer_vars.len != 0) {
        for (size_t at = 0; at < inst.args.len; at++) inst.args.ptr[at] = ms_ty_subst(&body->program->types, inst.args.ptr[at], tgt->outer_vars.ptr, tgt->outer_args.ptr, tgt->outer_vars.len);
        inst.ty = ms_ty_subst(&body->program->types, tgt->sig, tgt->vars.ptr, inst.args.ptr, inst.args.len);
      }
      body_report_own_variables(body, call, tgt, &inst, diags_before); sig = inst.ty; settle_typed(body, tgt, &inst.args);
      const MsTyTable *t = &body->program->types;
      for (size_t i = 0; i < matched->count; i++) {
        const MsTyParam *sp = &ms_ty_params(t, sig)[i];
        const MsTy param = sp->ty; const bool is_var = (sp->flags & MS_PARAM_VAR) != 0;
        const MsExpr *v = matched->slot[i] >= 0 ? call->u.call.args.ptr[matched->slot[i]].value : NULL;
        if (v != NULL && unapplied(body, ms_facts_type(body->facts, v->id))) body_set_type(body, v->id, param);
        if (v != NULL && arg_tys[i] != MS_TY_NONE) {
          if (is_var && body_mentions_vars(t, ms_ty_params(t, tgt->sig)[i].ty, &tgt->vars)) {
            const size_t before = body->program->diagnostics.len;
            body_check_var_assignable(body, v, arg_tys[i], param, (Context){.target = tgt, .index = i});
            if (body->program->diagnostics.len == before && arg_tys[i] != param &&
                ms_facts_conversion_of(body->facts, v->id, MS_CONV_INTERFACE_VIEW) == NULL)
              body_convert(body, v, arg_tys[i], param);
          } else if (!is_var && ms_ty_unwrap_nullable(t, param) == arg_tys[i])
            body_convert(body, v, arg_tys[i], param);
        }
      }
    } else {
      ok = false;
      if (inst.conflict != SIZE_MAX) body_report_conflict(body, call, tgt, &inst, arg_tys, matched, diags_before);
      else if (tgt->explicit_args.len > tgt->vars.len && !body->quiet)
        ms_check_report(body->program, body->module, call->pos, inst.code, ms_string_clone(&inst.message));
      else (void)body_report_inference_failure(body, call, tgt, &inst, written, matched, expected, diags_before, &partial);
    }
  }
  MsCall fact = {.node = call->id, .callee = tgt->ref, .callee_ty = sig, .constructor = tgt->constructor};
  fact.args = build_args(body, tgt, call, matched, &fact.arg_count);
  if (inst.args.len != 0) {
    MsTy *copy = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, inst.args.len);
    for (size_t i = 0; i < inst.args.len; i++) copy[i] = inst.args.ptr[i];
    fact.type_args = copy; fact.type_arg_count = (uint32_t)inst.args.len;
  }
  ms_facts_add_call(body->facts, &fact);
  const MsTy res = ms_ty_result(&body->program->types, sig);
  if (!tgt->c_fn) body_set_type(body, call->u.call.callee->id, sig);
  ms_instance_free(&inst); ms_ty_list_free(&typed);
  return ok ? res : partial;
}

static void append_callee_name(const Body *body, MsStrBuild *out, const MsExpr *callee) {
  if (callee->kind == MS_E_NAME) ms_strbuild_append(out, ms_check_span(body->program, callee->u.sym));
  else if (callee->kind == MS_E_MEMBER) { append_callee_name(body, out, callee->u.member.left); if (ms_strbuild_length(out) != 0) ms_strbuild_append_text(out, "."); ms_strbuild_append(out, ms_check_span(body->program, callee->u.member.name)); }
  else if (callee->kind == MS_E_APPLY) append_callee_name(body, out, callee->u.apply.left);
}

MsTy body_call(Body *body, const MsExpr *expr, MsTy expected) {
  Target tgt = {0}; MsTy res = MS_TY_NONE; const size_t diags_before = body->program->diagnostics.len; const MsExpr *callee = expr->u.call.callee;
  if (body_c_array_call(body, expr, &res) || body_array_fill(body, expr, &res)) return res;
  tgt.name_text = ms_strbuild_new(); append_callee_name(body, &tgt.name_text, callee); tgt.name = ms_strbuild_span(&tgt.name_text); tgt.nargs = expr->u.call.args.len;
  if (resolve_target(body, callee, expected, &tgt)) {
    if (body_report_optional_some(body, expr, &tgt)) { target_free(&tgt); return MS_TY_NONE; }
    body_extend_variadic(body, expr, &tgt);
    if (!tgt.builtin) body_deny_opaque_build(body, expr, &tgt);
    const size_t count = ms_ty_param_count(&body->program->types, tgt.sig), per_param = count + 1, per_var = tgt.vars.len + 1;
    _Static_assert(sizeof(MsTy) == sizeof(int32_t) && _Alignof(MsTy) == _Alignof(int32_t), "one block of 32-bit cells");
    int32_t *cells = MS_ARENA_NEW_ARRAY(&body->program->arena, int32_t, 2 * per_param + 2 * per_var + (expr->u.call.args.len + 1 + 3) / 4);
    Matched matched = {.slot = cells, .state = (uint8_t *)(cells + 2 * per_param + 2 * per_var), .count = count};
    MsTy *arg_tys = (MsTy *)(cells + per_param), *bound = (MsTy *)(cells + 2 * per_param), *shown = bound + per_var, hint[16] = {0};
    for (size_t i = 0; i < tgt.vars.len; i++) bound[i] = i < tgt.explicit_args.len ? tgt.explicit_args.ptr[i] : MS_TY_NONE;
    for (size_t i = 0; i < count; i++) matched.slot[i] = -1;
    match_args(body, &tgt, expr, &matched); result_hint(body, &tgt, expected, hint);
    tgt.journal = body->typed.len; tgt.calls_mark = body->facts->calls.len;
    type_args(body, &tgt, expr, &matched, arg_tys, bound, hint);
    for (size_t i = 0; i < tgt.vars.len; i++) shown[i] = bound[i] != MS_TY_NONE || i >= 16 ? bound[i] : hint[i];
    matched.bound = shown;
    body_report_arguments(body, &tgt, expr, &matched);
    res = finish_call(body, expr, &tgt, arg_tys, &matched, expected, diags_before);
    body_check_c_call(body, expr, tgt.ref, res, arg_tys, matched.count, matched.bound, tgt.vars.len);
    body_check_meta_call(body, expr, &tgt, matched.bound, tgt.vars.len);
    if (tgt.constructor && expected != MS_TY_NONE && body->program->diagnostics.len > diags_before && res != MS_TY_NONE && ms_ty_is(&body->program->types, res, MS_BUILTIN_Result) && !ms_ty_has_variable(&body->program->types, expected)) {
      const MsTy unwrapped = ms_ty_unwrap_nullable(&body->program->types, expected), plain = unwrapped != MS_TY_NONE ? unwrapped : expected;
      if (ms_ty_is(&body->program->types, plain, MS_BUILTIN_Result)) res = plain;
    }
  } else if (!body_report_call_fallback(body, expr, &tgt)) {
    const bool quiet = body->quiet, reported = body->program->diagnostics.len != diags_before;
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *v = expr->u.call.args.ptr[i].value;
      body->quiet = quiet || reported || !(v->kind == MS_E_LAMBDA && callee->kind == MS_E_MEMBER);
      (void)body_expr(body, v, MS_TY_NONE);
    }
    body->quiet = quiet;
  }
  target_free(&tgt);
  return res;
}
