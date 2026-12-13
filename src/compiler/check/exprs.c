/* compiler/check/exprs.c: names, members, applications, lists, maps, indexing and lambdas. */
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"

static MsName intern(const Body *body, const char *text) {
  return ms_names_intern(body->program->names, ms_span_of_text(text));
}

void body_resolve_type_args(Body *body, MsTypeRef *const *refs, uint32_t count, MsTyList *out) {
  for (uint32_t i = 0; i < count; i++) ms_ty_list_push(out, resolver_type(&body->resolver, refs[i]));
}

/* The type arguments written on a type that heads a case (`Box[Int].Full(1)`). More than the type declares is an
 * error, as it is in a written type; fewer are left for the payload to settle. */
bool body_resolve_head_args(Body *body, const MsExpr *applied, const MsSymbol *symbol, MsTyList *out) {
  body_resolve_type_args(body, applied->u.apply.types.ptr, applied->u.apply.types.len, out);
  const MsDef *def = body_def(body, symbol->ty);
  const size_t arity = def != NULL ? def->variables.len : 0;
  if (out->len <= arity) return true;
  if (!body->quiet)
    ms_check_reportf(body->program, body->module, applied->pos, arity == 1 ? MS_CHECK_TYPE : MS_CODE(3000, 20),
                     "%N takes %zu type %s, found %zu; remove the extra ones",
                     applied->u.apply.left->u.sym, arity, arity == 1 ? "argument" : "arguments", out->len);
  return false;
}

const MsSymbol *body_find_symbol(const Body *body, MsName name) {
  const MsCheckProgram *program = body->program;
  const MsModuleInfo *module = &program->modules.ptr[body->module];
  const MsSymbolId *found = ms_scope_get(&module->scope, name);
  if (found == NULL) found = ms_scope_get(&module->imports, name);
  MsSymbolId id = found != NULL ? *found : resolver_prelude_symbol(program, name);
  if (id == 0) {
    const MsSymbolId *core = ms_scope_get(&program->prelude_values, name);
    id = core != NULL ? *core : 0;
  }
  return id != 0 ? &program->symbols.ptr[id] : NULL;
}

bool body_find_namespace_member(Body *body, const MsExpr *ns_expr, MsName member, MsPos pos, bool report,
                                const MsSymbol **out) {
  if (ns_expr == NULL || ns_expr->kind != MS_E_NAME || body_find_local(body, ns_expr->u.sym) != NULL) return false;
  uint32_t target = 0;
  if (!ms_check_namespace_target(body->program, body->module, ns_expr->u.sym, &target)) return false;
  body_set_ref(body, ns_expr->id, (MsRef){.kind = MS_REF_MODULE, .decl = {.module = target, .node = 0}});
  const MsSymbolId id = ms_check_namespace_symbol(body->program, target, member);
  if (id != 0) {
    *out = &body->program->symbols.ptr[id];
    return true;
  }
  *out = NULL;
  if (report && !body->quiet && !body->program->modules.ptr[target].missing) {
    ms_check_reportf(body->program, body->module, pos, MS_CODE(2002, 0),
                     "module %N does not export %N", body->program->modules.ptr[target].id, member);
  }
  return true;
}

const MsDef *body_def(const Body *body, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&body->program->types, ty);
  const bool nominal = row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE || row->kind == MS_TY_CONTRACT ||
                       row->kind == MS_TY_NATIVE;
  return nominal && row->def != 0 ? ms_defs_get(&body->program->defs, row->def) : NULL;
}

bool body_field(Body *body, MsTy receiver, MsName name, MsTy *ty, uint32_t *index) {
  MsCheckProgram *program = body->program;
  const MsDef *def = body_def(body, receiver);
  if (def == NULL || ms_ty_kind(&program->types, receiver) != MS_TY_TYPE) return false;
  const MsTyRow *row = ms_ty_row(&program->types, receiver);
  for (uint32_t at = 0; at < def->fields.len; at++) {
    if (def->fields.ptr[at].name == name) {
      *index = at;
      *ty = row->arg_count != 0 && def->variables.len == row->arg_count
                ? ms_ty_subst(&program->types, def->fields.ptr[at].ty, def->variables.ptr,
                              ms_ty_args(&program->types, receiver), row->arg_count)
                : def->fields.ptr[at].ty;
      return true;
    }
  }
  return false;
}

const MsTyCase *body_case_of(Body *body, MsTy owner, MsName name, uint32_t *index) {
  const MsDef *def = body_def(body, owner);
  size_t at = 0;
  if (def == NULL || ms_ty_kind(&body->program->types, owner) != MS_TY_ALTERNATIVE || !ms_def_find_case(def, name, &at)) {
    return NULL;
  }
  *index = (uint32_t)at;
  return &def->cases.ptr[at];
}

static void check_case_symbol(Body *body, const MsSymbol *sym, MsName name, size_t *matches, MsTy *owner,
                              uint32_t *index) {
  uint32_t at = 0;
  if (sym->kind != MS_SYMBOL_TYPE || sym->ty == MS_TY_NONE ||
      ms_ty_kind(&body->program->types, sym->ty) != MS_TY_ALTERNATIVE ||
      body_case_of(body, sym->ty, name, &at) == NULL) {
    return;
  }
  *matches += *matches == 0 || *owner != sym->ty ? 1 : 0;
  *owner = *matches == 1 ? sym->ty : *owner;
  *index = *matches == 1 ? at : *index;
}

static void scan_case_scope(Body *body, const MsScope *scope, MsName name, size_t *matches, MsTy *owner,
                            uint32_t *index) {
  size_t cursor = 0;
  MsName key = 0;
  MsSymbolId *id = NULL;
  while (ms_scope_next(scope, &cursor, &key, &id)) {
    check_case_symbol(body, &body->program->symbols.ptr[*id], name, matches, owner, index);
  }
}

bool body_find_case(Body *body, MsName name, MsTy expected, const MsPos *at, MsTy *owner, uint32_t *index) {
  MsCheckProgram *program = body->program;
  const MsModuleInfo *module = &program->modules.ptr[body->module];
  size_t matches = 0;
  scan_case_scope(body, &module->scope, name, &matches, owner, index);
  scan_case_scope(body, &module->imports, name, &matches, owner, index);
  check_case_symbol(body, &program->symbols.ptr[resolver_prelude_symbol(program, intern(body, "Nullable"))], name,
                    &matches, owner, index);
  check_case_symbol(body, &program->symbols.ptr[resolver_prelude_symbol(program, intern(body, "Result"))], name,
                    &matches, owner, index);
  (void)expected;
  if (matches > 1 && at != NULL && !body->quiet) {
    ms_check_reportf(program, body->module, *at, MS_CHECK_RESOLUTION,
                     "ambiguous alternative case %N; qualify it with its type, e.g. Type.%N", name, name);
  }
  return matches == 1;
}

MsRef body_method_ref(const MsMethodMatch *match, MsTy receiver) {
  const MsMethodEntry *entry = match->entry;
  MsRef ref = {.kind = MS_REF_METHOD, .owner = receiver};
  if (entry != NULL) {
    ref.decl = (MsNodeRef){entry->module, entry->source->id};
    ref.kind = entry->source->func.body.len == 0 && !entry->source->func.deferred ? MS_REF_NATIVE : MS_REF_METHOD;
  } else if (match->operation != NULL) {
    ref.kind = match->native ? MS_REF_NATIVE : MS_REF_OPERATION;
    ref.decl = (MsNodeRef){match->operation->decl.file, match->operation->decl.node};
  }
  return ref;
}

MsTy body_bound_method_type(Body *body, const MsMethodMatch *match, MsTy receiver) {
  MsTy ty = match->ty;
  const MsMethod *source = match->entry != NULL ? match->entry->source
                         : (match->operation != NULL
                                ? ms_check_operation_declaration(body->program, receiver, match->operation)
                                : NULL);
  MsTyTable *types = &body->program->types;
  if (source == NULL || !source->holding || ms_ty_kind(types, ty) != MS_TY_FUNCTION || !ms_ty_result_ref(types, ty)) {
    return ty;
  }
  MsTyParamList params = {0};
  for (size_t at = 0; at < ms_ty_param_count(types, ty); at++) ms_ty_param_list_push(&params, ms_ty_params(types, ty)[at]);
  ty = ms_ty_function(types, body->program->names, params.ptr, (uint32_t)params.len, ms_ty_result(types, ty), false);
  ms_ty_param_list_free(&params);
  return ty;
}

MsRef body_symbol_ref(const Body *body, const MsSymbol *symbol) {
  (void)body;
  MsRefKind kind = symbol->kind == MS_SYMBOL_TYPE                            ? MS_REF_TYPE
                 : (symbol->decl != NULL && symbol->decl->kind == MS_D_CONST) ? MS_REF_CONSTANT
                 : (symbol->native == MS_NATIVE_BUILTIN || symbol->native == MS_NATIVE_EXTERN) ? MS_REF_NATIVE
                                                                                               : MS_REF_FUNCTION;
  return (MsRef){.kind = kind, .decl = {symbol->module, symbol->decl != NULL ? symbol->decl->id : 0}};
}

static MsTy generic_as_value(Body *body, const MsSymbol *symbol, MsTy expected) {
  MsTyTable *types = &body->program->types;
  if (symbol->kind != MS_SYMBOL_FN || symbol->var_count == 0 || symbol->var_count > 16 || expected == MS_TY_NONE ||
      ms_ty_row(types, expected)->id != ms_ty_row(types, symbol->ty)->id) {
    return symbol->ty;
  }
  const MsTy *vars = body->program->symbol_vars.ptr + symbol->var_at;
  MsTy bound[16] = {0};
  if (!ms_check_unify(types, symbol->ty, expected, vars, symbol->var_count, bound)) return symbol->ty;
  for (uint32_t i = 0; i < symbol->var_count; i++) {
    if (bound[i] == MS_TY_NONE) return symbol->ty;
  }
  return ms_ty_subst(types, symbol->ty, vars, bound, symbol->var_count);
}

/* The context a case of `owner` is read against: where a `T?` is expected, a case of T itself fills the payload. */
static MsTy case_context(const Body *body, MsTy owner, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  const MsTy payload = expected != MS_TY_NONE ? ms_ty_unwrap_nullable(types, expected) : MS_TY_NONE;
  return payload != MS_TY_NONE && !ms_ty_is(types, owner, MS_BUILTIN_Nullable) ? payload : expected;
}

static MsTy symbol_expr(Body *body, const MsExpr *expr, MsName name, const MsSymbol *symbol, MsTy expected) {
  if (symbol->kind == MS_SYMBOL_TYPE) {
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "type name requires a constructor call; write %N(field: value, ...) to build a value", name);
    }
    body_set_ref(body, expr->id, body_symbol_ref(body, symbol));
    return MS_TY_NONE;
  }
  const MsRef ref = body_symbol_ref(body, symbol);
  body_set_ref(body, expr->id, ref);
  if (ref.kind != MS_REF_CONSTANT && symbol->kind == MS_SYMBOL_FN && symbol->var_count != 0 && expected == MS_TY_NONE) {
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "a generic function value requires explicit specialization; write %N[Type] or call it with arguments", name);
    }
    return MS_TY_NONE;
  }
  if (ref.kind == MS_REF_CONSTANT) return body_constant_type(body, symbol);
  if (body_is_c_function(body, symbol) && !body->quiet) body_report_c_value(body, expr->pos, ms_names_span(body->program->names, name));
  const MsTy value = generic_as_value(body, symbol, expected);
  uint32_t home = 0;
  const MsParams *declared = symbol->kind == MS_SYMBOL_FN ? body_function_params(body, expr, value, &home) : NULL;
  bool changes = false, defaults = false;
  for (uint32_t at = 0; declared != NULL && at < declared->len; at++) {
    changes = changes || declared->ptr[at]->is_mutable;
    defaults = defaults || declared->ptr[at]->def != NULL;
  }
  if (changes && defaults) {
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3000, 18),
                       "%N has both a var parameter and a parameter default, so it cannot be a function value; call %N from a closure that supplies the default",
                       name, name);
    }
    return MS_TY_NONE;
  }
  return value;
}

static MsTy name_expr(Body *body, const MsExpr *expr, MsTy expected) {
  const MsName name = expr->u.sym;
  const MsLocal *local = body_find_any_local(body, name);
  if (local != NULL && local->rejected) {
    body_report_unknown_binding(body, expr->pos, name, true);
    return MS_TY_NONE;
  }
  if (local != NULL) {
    body_set_ref(body, expr->id, body_local_ref(body, local));
    return local->narrowed != MS_TY_NONE ? local->narrowed : local->ty;
  }
  const MsSymbol *symbol = body_find_symbol(body, name);
  if (symbol != NULL) return symbol_expr(body, expr, name, symbol, expected);
  uint32_t ns_target = 0;
  if (ms_check_namespace_target(body->program, body->module, name, &ns_target)) {
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "module namespace %N cannot be used as a value; access an export with %N.name", name, name);
    }
    body_set_ref(body, expr->id, (MsRef){.kind = MS_REF_MODULE, .decl = {.module = ns_target, .node = 0}});
    return MS_TY_NONE;
  }
  const MsSpan text = ms_names_span(body->program->names, name);
  if (ms_builtin_primitive(text) != MS_BUILTIN_NONE) {
    if (!body->quiet) {
      ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE,
                       "%S is a type name, not a value; write a value of the type instead", text);
    }
    return MS_TY_NONE;
  }
  if (ms_span_is_text(text, "__LINE__")) return body_primitive(body, MS_BUILTIN_Int);
  if (ms_span_is_text(text, "__FILE__")) return body_primitive(body, MS_BUILTIN_String);
  if (ms_span_is_text(text, "fixture") && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(2001, 6),
                     "fixture is available only in tests with a local make_fixture factory; declare fn make_fixture() returning a concrete TestHooks implementer in this file");
    return MS_TY_NONE;
  }
  MsTy owner = MS_TY_NONE;
  uint32_t index = 0;
  if (body_find_case(body, name, expected, &expr->pos, &owner, &index)) {
    const MsTy want = case_context(body, owner, expected);
    const bool fits = want != MS_TY_NONE && ms_ty_row(&body->program->types, want)->id == ms_ty_row(&body->program->types, owner)->id;
    owner = fits ? want : owner;
    body_set_ref(body, expr->id, (MsRef){.kind = MS_REF_CASE, .index = index, .owner = owner});
    return owner;
  }
  body_report_unknown_binding(body, expr->pos, name, true);
  return MS_TY_NONE;
}

static MsTy infer_case_owner(Body *body, const MsExpr *expr, MsTy owner, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  if (!body_has_foreign_variable(body, owner)) return owner;
  expected = case_context(body, owner, expected);
  if (expected != MS_TY_NONE && ms_ty_kind(types, expected) == ms_ty_kind(types, owner) &&
      ms_ty_row(types, expected)->def == ms_ty_row(types, owner)->def && !ms_ty_is_invalid(types, expected)) {
    return expected;
  }
  if (body->defer_uninferred) body->uninferred++;
  else body_report_uninferred_case(body, expr, owner);
  return MS_TY_NONE;
}

static bool type_member(Body *body, const MsExpr *expr, MsTy expected, MsTy *ty) {
  const MsExpr *left = expr->u.member.left;
  const bool applied = left->kind == MS_E_APPLY && (left->u.apply.left->kind == MS_E_NAME || left->u.apply.left->kind == MS_E_MEMBER) &&
                       left->u.apply.types.len != 0;
  const MsExpr *named = applied ? left->u.apply.left : left;
  const MsSymbol *symbol = NULL;
  bool from_ns = false;
  if (named->kind == MS_E_NAME) {
    if (body_find_local(body, named->u.sym) != NULL) return false;
    symbol = body_find_symbol(body, named->u.sym);
  } else if (named->kind == MS_E_MEMBER) {
    from_ns = body_find_namespace_member(body, named->u.member.left, named->u.member.name, named->pos, false, &symbol);
    if (!from_ns) return false;
  } else return false;
  if (!from_ns && symbol == NULL && body_report_primitive_member(body, named, expr->pos, expr->u.member.name, false)) {
    *ty = MS_TY_NONE;
    return true;
  }
  if (symbol == NULL || symbol->kind != MS_SYMBOL_TYPE) return false;
  MsTy owner = symbol->ty;
  if (ms_ty_is(&body->program->types, owner, MS_BUILTIN_Result) && body_report_type_member(body, expr->pos, owner, expr->u.member.name, false)) {
    *ty = MS_TY_NONE;
    return true;
  }
  if (applied) {
    MsTyList args = {0};
    const bool fits = body_resolve_head_args(body, left, symbol, &args);
    if (fits) owner = resolver_apply(body->program, symbol->ty, args.ptr, args.len);
    ms_ty_list_free(&args);
    if (!fits) { *ty = MS_TY_NONE; return true; }
    body_set_ref(body, named->id, body_symbol_ref(body, symbol));
  }
  body_set_ref(body, left->id, body_symbol_ref(body, symbol));
  body_set_type(body, left->id, owner);
  if (body_report_type_member(body, expr->pos, owner, expr->u.member.name, false)) { *ty = MS_TY_NONE; return true; }
  uint32_t index = 0;
  const MsTyCase *kase = body_case_of(body, owner, expr->u.member.name, &index);
  if (kase != NULL) {
    if (kase->fields.len == 0) (void)body_opaque_deniedf(body, expr->pos, owner, MS_CHECK_TYPE, "case %N cannot be built here", expr->u.member.name);
    const MsTy inferred = !applied && kase->fields.len == 0 ? infer_case_owner(body, expr, owner, expected) : owner;
    body_set_ref(body, expr->id, (MsRef){.kind = MS_REF_CASE, .index = index, .owner = inferred != MS_TY_NONE ? inferred : owner});
    *ty = inferred;
  } else {
    *ty = MS_TY_NONE;
    body_report_unknown_case(body, expr->pos, expr->u.member.name, owner, false);
  }
  return true;
}

static void report_ownership(Body *body, MsPos pos, const char *text) {
  if (!body->quiet) {
    ms_check_diag_list_push(&body->program->ownership,
                            (MsCheckDiag){.module = body->module, .pos = pos, .phase = MS_CHECK_TYPE,
                                          .stage = MS_STAGE_WALK, .message = ms_string_from_span(ms_span_of_text(text))});
  }
}

static bool takes_element_mutator(const MsTyTable *types, MsTy method, MsTy receiver) {
  for (size_t at = 0; ms_ty_kind(types, method) == MS_TY_FUNCTION && at < ms_ty_param_count(types, method); at++) {
    const MsTy cb = ms_ty_params(types, method)[at].ty;
    for (size_t i = 0; ms_ty_kind(types, cb) == MS_TY_FUNCTION && i < ms_ty_param_count(types, cb); i++) {
      const MsTyParam *p = &ms_ty_params(types, cb)[i];
      for (size_t a = 0; (p->flags & MS_PARAM_VAR) != 0 && a < ms_ty_arg_count(types, receiver); a++) {
        if (ms_ty_args(types, receiver)[a] == p->ty) return true;
      }
    }
  }
  return false;
}

static bool set_field(Body *body, MsTy receiver, MsName name, MsTy *ty) {
  MsTyTable *types = &body->program->types;
  const MsTyVariable *var = ms_ty_kind(types, receiver) == MS_TY_VARIABLE ? ms_ty_variable(types, receiver) : NULL;
  for (size_t at = 0; var != NULL && at < var->bounds.len; at++) {
    const MsTy set = var->bounds.ptr[at];
    if (!ms_ty_is(types, set, MS_BUILTIN_TypeSet) || ms_ty_arg_count(types, set) == 0) continue;
    MsTy shared = MS_TY_NONE;
    for (uint32_t m = 0; m < ms_ty_arg_count(types, set); m++) {
      MsTy field = MS_TY_NONE;
      uint32_t idx = 0;
      if (!body_field(body, ms_ty_args(types, set)[m], name, &field, &idx) || (m != 0 && field != shared)) return false;
      shared = field;
    }
    *ty = shared;
    return true;
  }
  return false;
}

static MsTy member_expr(Body *body, const MsExpr *expr, MsTy expected) {
  const MsSymbol *ns_sym = NULL;
  if (body_find_namespace_member(body, expr->u.member.left, expr->u.member.name, expr->pos, true, &ns_sym)) {
    return ns_sym == NULL ? MS_TY_NONE : symbol_expr(body, expr, expr->u.member.name, ns_sym, expected);
  }
  MsTy ty = MS_TY_NONE;
  if (type_member(body, expr, expected, &ty)) return ty;
  const MsTy receiver = body_expr(body, expr->u.member.left, MS_TY_NONE);
  const MsTyTable *types = &body->program->types;
  uint32_t index = 0;
  if (body_field(body, receiver, expr->u.member.name, &ty, &index)) {
    if (ms_ty_kind(types, receiver) == MS_TY_TYPE) {
      (void)body_opaque_deniedf(body, expr->pos, receiver, MS_CHECK_TYPE, "field %N is hidden", expr->u.member.name);
    }
    body_set_ref(body, expr->id, (MsRef){.kind = MS_REF_FIELD, .index = index, .owner = receiver});
    return ty;
  }
  if (set_field(body, receiver, expr->u.member.name, &ty)) return ty;
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, receiver, expr->u.member.name, &found);
  MsTy owner = receiver;
  if (found.len == 0) {
    const MsTy inner = body_shared_inner(types, receiver);
    if (inner != MS_TY_NONE) {
      if (body_field(body, inner, expr->u.member.name, &ty, &index)) {
        if (ms_ty_kind(types, inner) == MS_TY_TYPE) {
          (void)body_opaque_deniedf(body, expr->pos, inner, MS_CHECK_TYPE, "field %N is hidden", expr->u.member.name);
        }
        body_add_shared_borrow(body, expr->u.member.left, receiver, inner);
        body_set_ref(body, expr->id, (MsRef){.kind = MS_REF_FIELD, .index = index, .owner = inner});
        ms_method_match_list_free(&found);
        return ty;
      }
      ms_check_find_method(body->program, inner, expr->u.member.name, &found);
      if (found.len != 0) {
        owner = inner;
        body_add_shared_borrow(body, expr->u.member.left, receiver, inner);
      }
    }
  }
  if (found.len != 0) {
    ty = body_bound_method_type(body, &found.ptr[0], owner);
    const MsRef mref = body_method_ref(&found.ptr[0], owner);
    body_set_ref(body, expr->id, mref);
    if ((ms_ty_is(types, owner, MS_BUILTIN_Ptr) || ms_ty_is(types, owner, MS_BUILTIN_ConstPtr) ||
         ms_ty_is(types, owner, MS_BUILTIN_CFn)) && mref.kind == MS_REF_NATIVE && !body->quiet) {
      body_report_c_value(body, expr->pos, ms_names_span(body->program->names, expr->u.member.name));
    }
    const MsExpr *root = expr->u.member.left;
    const MsLocal *home = root->kind == MS_E_NAME ? body_find_local(body, root->u.sym) : NULL;
    if (found.ptr[0].entry != NULL && !body->quiet &&
        ((found.ptr[0].entry->source->mutating && (home == NULL || owner != receiver)) ||
         (found.ptr[0].entry->source->consuming && owner != receiver))) {
      report_ownership(body, expr->pos,
                       owner != receiver
                           ? (found.ptr[0].entry->source->consuming
                                  ? "cannot take a consuming method value directly from a Shared value; call `.take()` first"
                                  : "cannot take a mutating method value directly from a Shared value; call `.edit()` first")
                           : "a method value that changes its receiver must come from a variable, like `xs.append`; call the method, or write a closure");
    }
    if (home != NULL && takes_element_mutator(types, ty, owner)) {
      report_ownership(body, expr->pos,
                       "this method takes a callback that can change the receiver's elements, so it cannot be used as a value; call it, or write a closure");
    }
  } else {
    body_report_unknown_member(body, expr, receiver);
  }
  ms_method_match_list_free(&found);
  return ty;
}

MsTy body_std_type(Body *body, const char *name, const MsTy *args, size_t count) {
  const MsSymbolId id = resolver_prelude_symbol(body->program, intern(body, name));
  return id == 0 ? MS_TY_NONE : resolver_apply(body->program, body->program->symbols.ptr[id].ty, args, count);
}

static MsTy expected_arg(const Body *body, MsTy expected, MsBuiltin builtin, size_t at) {
  const MsTyTable *types = &body->program->types;
  const MsTy present = expected != MS_TY_NONE ? ms_ty_unwrap_nullable(types, expected) : MS_TY_NONE;
  if (present != MS_TY_NONE) expected = present;
  return expected != MS_TY_NONE && ms_ty_is(types, expected, builtin) && ms_ty_arg_count(types, expected) > at
             ? ms_ty_args(types, expected)[at] : MS_TY_NONE;
}

static MsTy none_widened(Body *body, MsExpr *const *entries, size_t count) {
  bool has_none = false;
  const MsExpr *typed = NULL;
  for (size_t i = 0; i < count; i++) {
    const bool none = body_is_none_name(body, entries[i]);
    has_none = has_none || none;
    typed = typed == NULL && !none ? entries[i] : typed;
  }
  if (!has_none || typed == NULL) return MS_TY_NONE;
  const bool quiet = body->quiet;
  body->quiet = true;
  const MsTy value = body_expr(body, typed, MS_TY_NONE);
  body->quiet = quiet;
  if (ms_ty_has_invalid(&body->program->types, value) || ms_ty_is(&body->program->types, value, MS_BUILTIN_Nullable)) return MS_TY_NONE;
  return body_std_type(body, "Nullable", &value, 1);
}

static MsTy literal_entry(Body *body, const MsExpr *entry, size_t ordinal, MsTy expected, bool defer) {
  const bool was = body->defer_uninferred;
  body->defer_uninferred = defer;
  const MsTy item = body_expect(body, entry, expected, (Context){.index = ordinal, .entry = true});
  body->defer_uninferred = was;
  return item;
}

static MsTy list_expr(Body *body, const MsExpr *expr, MsTy expected) {
  if (expected != MS_TY_NONE && body_c_array_info(body, expected, NULL, NULL)) return body_c_array_list_literal(body, expr, expected);
  MsTy element = expected_arg(body, expected, MS_BUILTIN_List, 0);
  if (element != MS_TY_NONE && body_has_foreign_variable(body, element)) element = MS_TY_NONE;
  if (element == MS_TY_NONE) element = none_widened(body, expr->u.list.ptr, expr->u.list.len);
  bool unknown = false;
  uint32_t waiting_stack[32];
  uint32_t *waiting = expr->u.list.len <= 32 ? waiting_stack : MS_ARENA_NEW_ARRAY(&body->program->arena, uint32_t, expr->u.list.len);
  uint32_t waits = 0;
  for (uint32_t i = 0; i < expr->u.list.len; i++) {
    const uint32_t before = body->uninferred;
    const MsTy item = literal_entry(body, expr->u.list.ptr[i], (size_t)i + 1, element, element == MS_TY_NONE);
    if (item == MS_TY_NONE && body->uninferred != before) { waiting[waits++] = i; continue; }
    unknown = unknown || item == MS_TY_NONE;
    element = element == MS_TY_NONE ? item : element;
  }
  for (uint32_t at = 0; at < waits; at++) {
    const MsTy item = literal_entry(body, expr->u.list.ptr[waiting[at]], (size_t)waiting[at] + 1, element, false);
    unknown = unknown || item == MS_TY_NONE;
    element = element == MS_TY_NONE ? item : element;
  }
  if (element == MS_TY_NONE || unknown) {
    if (expr->u.list.len == 0 && expected == MS_TY_NONE && !body->quiet) body_report_empty_literal(body, expr);
    if (expr->u.list.len != 0) return MS_TY_NONE;
    const MsTyTable *types = &body->program->types;
    if (expected == MS_TY_NONE || ms_ty_is(types, expected, MS_BUILTIN_List) || ms_ty_is(types, expected, MS_BUILTIN_Nullable) ||
        ms_ty_kind(types, expected) == MS_TY_VARIABLE) {
      return expected;
    }
    element = body_primitive(body, MS_BUILTIN_Never);
  }
  return body_std_type(body, "List", &element, 1);
}

static MsTy map_expr(Body *body, const MsExpr *expr, MsTy expected) {
  MsTy args[2] = {expected_arg(body, expected, MS_BUILTIN_Map, 0), expected_arg(body, expected, MS_BUILTIN_Map, 1)};
  if (args[1] == MS_TY_NONE && expr->u.map.len != 0) {
    MsExpr **values = MS_ARENA_NEW_ARRAY(&body->program->arena, MsExpr *, expr->u.map.len);
    for (uint32_t i = 0; i < expr->u.map.len; i++) values[i] = expr->u.map.ptr[i].value;
    args[1] = none_widened(body, values, expr->u.map.len);
  }
  for (uint32_t i = 0; i < expr->u.map.len; i++) {
    const MsTy k = literal_entry(body, expr->u.map.ptr[i].key, (size_t)i * 2 + 1, args[0], body->defer_uninferred);
    const MsTy v = literal_entry(body, expr->u.map.ptr[i].value, (size_t)i * 2 + 2, args[1], body->defer_uninferred);
    args[0] = args[0] == MS_TY_NONE ? k : args[0];
    args[1] = args[1] == MS_TY_NONE ? v : args[1];
  }
  if ((args[0] == MS_TY_NONE || args[1] == MS_TY_NONE) && expr->u.map.len == 0 && expected == MS_TY_NONE && !body->quiet) {
    body_report_empty_literal(body, expr);
  }
  const MsTyTable *types = &body->program->types;
  if (expr->u.map.len == 0 && expected != MS_TY_NONE && !ms_ty_is(types, expected, MS_BUILTIN_Map) &&
      !ms_ty_is(types, expected, MS_BUILTIN_Nullable) && ms_ty_kind(types, expected) != MS_TY_VARIABLE) {
    args[0] = args[1] = body_primitive(body, MS_BUILTIN_Never);
  }
  return args[0] == MS_TY_NONE || args[1] == MS_TY_NONE ? expected : body_std_type(body, "Map", args, 2);
}

static bool explicit_function_value(Body *body, const MsExpr *expr, MsTy *ty) {
  if (expr->kind != MS_E_APPLY || expr->u.apply.types.len == 0) return false;
  const MsExpr *left = expr->u.apply.left;
  const MsSymbol *sym = NULL;
  if (left->kind == MS_E_NAME) {
    if (body_find_local(body, left->u.sym) != NULL) return false;
    sym = body_find_symbol(body, left->u.sym);
  } else if (left->kind == MS_E_MEMBER) {
    if (!body_find_namespace_member(body, left->u.member.left, left->u.member.name, left->pos, false, &sym)) return false;
  } else return false;
  if (sym == NULL || sym->kind != MS_SYMBOL_FN || sym->var_count != expr->u.apply.types.len || sym->ty == MS_TY_NONE) return false;
  MsTyList args = {0};
  body_resolve_type_args(body, expr->u.apply.types.ptr, expr->u.apply.types.len, &args);
  if (body_is_c_function(body, sym) && !body->quiet) body_report_c_value(body, expr->pos, ms_names_span(body->program->names, sym->name));
  const MsRef ref = body_symbol_ref(body, sym);
  body_set_ref(body, expr->u.apply.left->id, ref);
  body_set_ref(body, expr->id, ref);
  *ty = ms_ty_subst(&body->program->types, sym->ty, body->program->symbol_vars.ptr + sym->var_at, args.ptr, args.len);
  ms_ty_list_free(&args);
  return true;
}

static bool explicit_method_value(Body *body, const MsExpr *expr, MsTy *ty) {
  const MsExpr *member = expr->kind == MS_E_APPLY ? expr->u.apply.left : NULL;
  if (member == NULL || expr->u.apply.types.len == 0 || member->kind != MS_E_MEMBER) return false;
  const MsTy method = member_expr(body, member, MS_TY_NONE);
  body_set_type(body, member->id, method);
  const MsTy receiver = ms_facts_type(body->facts, member->u.member.left->id);
  MsMethodMatchList found = {0};
  ms_check_find_method(body->program, receiver, member->u.member.name, &found);
  const MsMethodEntry *entry = found.len != 0 ? found.ptr[0].entry : NULL;
  const size_t own = entry != NULL ? entry->variables.len - entry->shared : 0;
  if (entry == NULL || own < expr->u.apply.types.len) { ms_method_match_list_free(&found); return false; }
  MsTyList args = {0}, names = {0}, values = {0};
  body_resolve_type_args(body, expr->u.apply.types.ptr, expr->u.apply.types.len, &args);
  const MsTyTable *types = &body->program->types;
  for (size_t at = 0; at < entry->shared && at < ms_ty_arg_count(types, receiver); at++) {
    ms_ty_list_push(&names, entry->variables.ptr[at]);
    ms_ty_list_push(&values, ms_ty_args(types, receiver)[at]);
  }
  for (size_t at = 0; at < args.len; at++) {
    ms_ty_list_push(&names, entry->variables.ptr[entry->shared + at]);
    ms_ty_list_push(&values, args.ptr[at]);
  }
  bool ok = true;
  for (size_t at = args.len; at < own; at++) {
    const MsTyVariable *rec = ms_ty_variable(&body->program->types, entry->variables.ptr[entry->shared + at]);
    if (rec == NULL || rec->default_ty == MS_TY_NONE) { ok = false; break; }
    const MsTy fixed = ms_ty_subst(&body->program->types, rec->default_ty, names.ptr, values.ptr, names.len);
    ms_ty_list_push(&args, fixed);
    ms_ty_list_push(&names, entry->variables.ptr[entry->shared + at]);
    ms_ty_list_push(&values, fixed);
  }
  if (ok) {
    body_set_ref(body, expr->id, *ms_facts_ref(body->facts, member->id));
    *ty = ms_ty_subst(&body->program->types, method, entry->variables.ptr + entry->shared, args.ptr, args.len);
  }
  ms_ty_list_free(&names); ms_ty_list_free(&values); ms_ty_list_free(&args); ms_method_match_list_free(&found);
  return ok;
}

static MsTy index_expr(Body *body, const MsExpr *expr) {
  MsExpr *left = NULL, *index = NULL;
  MsTy fn = MS_TY_NONE;
  if (explicit_function_value(body, expr, &fn) || explicit_method_value(body, expr, &fn)) return fn;
  if (!ms_expr_index(expr, &left, &index)) return MS_TY_NONE;
  const MsTyTable *types = &body->program->types;
  const MsTy receiver = body_expr(body, left, MS_TY_NONE);
  if (ms_ty_is_invalid(types, receiver) && index->kind == MS_E_NAME) return MS_TY_NONE;
  const bool map = ms_ty_is(types, receiver, MS_BUILTIN_Map) && ms_ty_arg_count(types, receiver) == 2;
  const bool list = ms_ty_is(types, receiver, MS_BUILTIN_List) && ms_ty_arg_count(types, receiver) == 1;
  MsTy c_arr_elem = MS_TY_NONE;
  const bool c_arr = body_c_array_info(body, receiver, NULL, &c_arr_elem), memory = body_is_c_memory(body, receiver);
  const bool bytes = ms_ty_is(types, receiver, MS_BUILTIN_Bytes);
  if (!map && !list && !c_arr && !memory && !bytes && !ms_ty_is_invalid(types, receiver) &&
      !ms_ty_is(types, receiver, MS_BUILTIN_String)) {
    MsMethodMatchList found = {0};
    ms_check_find_method(body->program, receiver, intern(body, "at"), &found);
    if (found.len == 1 && ms_ty_kind(types, found.ptr[0].ty) == MS_TY_FUNCTION &&
        ms_ty_param_count(types, found.ptr[0].ty) == 1) {
      const MsTy key_ty = ms_ty_params(types, found.ptr[0].ty)[0].ty;
      const MsTy elem_ty = ms_ty_unref(types, ms_ty_result(types, found.ptr[0].ty));
      (void)body_expect(body, index, key_ty, (Context){0});
      body_set_ref(body, expr->id, body_method_ref(&found.ptr[0], receiver));
      ms_method_match_list_free(&found);
      return elem_ty;
    }
    ms_method_match_list_free(&found);
  }
  const MsTy key = map ? ms_ty_args(types, receiver)[0] : body_primitive(body, MS_BUILTIN_Int);
  if (!map && (list || c_arr || memory || bytes)) body_subscript(body, index);
  else (void)(map ? body_expect(body, index, key, (Context){0}) : body_expr(body, index, key));
  if (c_arr) return c_arr_elem;
  if (memory) return ms_ty_args(types, receiver)[0];
  if (list) { body_check_constant_index(body, expr, left, index); return ms_ty_args(types, receiver)[0]; }
  if (map) return ms_ty_args(types, receiver)[1];
  if (bytes) return body_primitive(body, MS_BUILTIN_UInt8);
  if (!ms_ty_is_invalid(types, receiver) && !body->quiet) {
    ms_check_reportf(body->program, body->module, expr->pos, MS_CHECK_TYPE, "%s",
                     ms_ty_is(types, receiver, MS_BUILTIN_String)
                         ? "indexing a String by integer is not supported; use for c in s.chars(), s.scalar_at(offset, default) at a byte offset, or s.slice(start, end)"
                         : "indexing requires List[T], Map[K, V], Bytes, CMemory[T], or an Indexed[K, V] type; implement 'hold fn at(key K) &V' or use the receiver's lookup method");
  }
  return MS_TY_NONE;
}

bool body_has_foreign_variable(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (!ms_ty_has_variable(types, ty)) return false;
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    for (size_t i = 0; i < body->resolver.types.len; i++) if (body->resolver.types.ptr[i] == ty) return false;
    return true;
  }
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) if (body_has_foreign_variable(body, ms_ty_args(types, ty)[i])) return true;
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) if (body_has_foreign_variable(body, ms_ty_params(types, ty)[i].ty)) return true;
  return ms_ty_kind(types, ty) == MS_TY_FUNCTION && body_has_foreign_variable(body, ms_ty_result(types, ty));
}

static MsTy lambda_expr(Body *body, const MsExpr *expr, MsTy expected) {
  const MsTyTable *types = &body->program->types;
  const MsTy opt_fn = ms_ty_unwrap_nullable(types, expected);
  if (opt_fn != MS_TY_NONE && ms_ty_kind(types, opt_fn) == MS_TY_FUNCTION) expected = opt_fn;
  bool shaped = expected != MS_TY_NONE && ms_ty_kind(types, expected) == MS_TY_FUNCTION, miscounted = false;
  if (shaped && ms_ty_param_count(types, expected) != expr->u.lambda.params.len) {
    if (!body->quiet) {
      const size_t want = ms_ty_param_count(types, expected);
      ms_check_reportf(body->program, body->module, expr->pos, MS_CODE(3000, 18),
                       "callback parameter count does not match its context; the context expects %zu parameter%s, "
                       "found %zu, so write exactly the parameters its context declares",
                       want, want == 1 ? "" : "s", (size_t)expr->u.lambda.params.len);
    }
    shaped = false;
    miscounted = true;
  }
  MsTyParamList params = {0};
  const size_t mark = body_scope_mark(body), narrow = body_narrow_mark(body);
  body->depth++;
  for (uint32_t i = 0; i < expr->u.lambda.params.len; i++) {
    const MsParam *p = expr->u.lambda.params.ptr[i];
    for (uint32_t before = 0; !body->quiet && before < i; before++) {
      if (expr->u.lambda.params.ptr[before]->name == p->name) {
        ms_check_reportf(body->program, body->module, p->pos, MS_CODE(3000, 18),
                         "duplicate parameter or field %N; each name may appear once, so rename one", p->name);
        break;
      }
    }
    MsTy ty = p->ty != NULL ? resolver_type(&body->resolver, p->ty) : MS_TY_NONE;
    ty = ty == MS_TY_NONE && shaped && i < ms_ty_param_count(types, expected) ? ms_ty_params(types, expected)[i].ty : ty;
    if (p->ty == NULL && ty != MS_TY_NONE && shaped && body_has_foreign_variable(body, ty)) ty = MS_TY_NONE;
    if (ty == MS_TY_NONE && p->ty == NULL && !miscounted && !body->quiet) {
      ms_check_reportf(body->program, body->module, p->pos, MS_CODE(3080, 1),
                       "cannot infer callback parameter %N; provide a type or a known function context: a closure bound to a variable has none, "
                       "so write the parameter types and result, as in `fn(n Int) Int => n * 2`", p->name);
    }
    MsLocal *local = body_declare(body, p->name, ty, MS_REF_PARAM, p->is_mutable, p->id, p->pos);
    local->id = i;
    body_set_type(body, p->id, ty);
    body_set_ref(body, p->id, body_local_ref(body, local));
    const uint8_t ctx_modes = shaped && i < ms_ty_param_count(types, expected)
                                  ? (uint8_t)(ms_ty_params(types, expected)[i].flags & (MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD))
                                  : 0;
    const uint8_t written = (uint8_t)((p->is_mutable ? MS_PARAM_VAR : 0) | (p->moving ? MS_PARAM_MOVE : 0) | (p->holding ? MS_PARAM_HOLD : 0));
    ms_ty_param_list_push(&params, (MsTyParam){.name = p->name, .ty = ty,
                                               .flags = (uint8_t)(ms_ty_param_flags(types, (uint8_t)(written | ctx_modes), ty) |
                                                                  (p->def != NULL ? MS_PARAM_LIFTED : 0))});
    if (p->def != NULL) (void)body_expr(body, p->def, ty);
  }
  MsTy result = expr->u.lambda.result != NULL ? resolver_type(&body->resolver, expr->u.lambda.result) : MS_TY_NONE;
  result = result == MS_TY_NONE && shaped && !body_has_foreign_variable(body, ms_ty_result(types, expected))
               ? ms_ty_result(types, expected) : result;
  const MsTy saved_res = body->result, saved_hint = body->hint, saved_ret = body->returned;
  const MsExpr *const saved_ret_expr = body->returned_expr;
  const bool saved_saw = body->saw_return, saved_settling = body->settling;
  const size_t saved_tries = body->pending_tries.len;
  body->hint = result == MS_TY_NONE && shaped ? ms_ty_result(types, expected) : MS_TY_NONE;
  body->result = result;
  body->returned = MS_TY_NONE;
  body->returned_expr = NULL;
  body->saw_return = false;
  body->settling = result == MS_TY_NONE;
  body_statements(body, expr->u.lambda.body);
  if (body->settling && body->returned_expr != NULL && ms_ty_has_invalid(types, body->returned)) {
    body->settling = false; /* no return settled it: check the first one again so it reports what it could not infer */
    body->returned = body_expr(body, body->returned_expr, body->hint);
  }
  body->settling = saved_settling;
  const bool unknown_return = result == MS_TY_NONE && body->saw_return && body->returned == MS_TY_NONE;
  result = result == MS_TY_NONE ? body->returned : result;
  const MsTy final_result = result != MS_TY_NONE || unknown_return ? result : body_primitive(body, MS_BUILTIN_Void);
  const bool result_ref = expr->u.lambda.result != NULL ? expr->u.lambda.result->is_ref
                                                        : (shaped && ms_ty_result_ref(types, expected));
  body_check_pending_try(body, saved_tries, final_result);
  body->pending_tries.len = saved_tries;
  body->saw_return = saved_saw;
  body->result = saved_res;
  body->hint = saved_hint;
  body->returned = saved_ret;
  body->returned_expr = saved_ret_expr;
  body->depth--;
  body_scope_reset(body, mark);
  body_narrow_reset(body, narrow);
  const MsTy ty = ms_ty_function(&body->program->types, body->program->names, params.ptr, (uint32_t)params.len,
                                 final_result, result_ref);
  ms_ty_param_list_free(&params);
  return ty;
}

MsTy body_expr(Body *body, const MsExpr *expr, MsTy stored) {
  /* Where a borrow is expected, the expression is typed as the value a borrow is taken of. */
  const MsTy expected = ms_ty_unref(&body->program->types, stored);
  MsTy ty = MS_TY_NONE;
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_TEXT: ty = body_literal(body, expr, expected); break;
  case MS_E_NAME: ty = name_expr(body, expr, expected); break;
  case MS_E_MEMBER: ty = member_expr(body, expr, expected); break;
  case MS_E_APPLY: case MS_E_INDEX: ty = index_expr(body, expr); break;
  case MS_E_PROBE: {
    if (expr != body->borrowing_probe) {
      report_ownership(body, expr->pos, "`?` after an index is only written as `if var name = place[key]?`, where it borrows the entry in place");
    }
    const MsTy entry = body_expr(body, expr->u.bin.left, MS_TY_NONE);
    ty = entry == MS_TY_NONE ? MS_TY_NONE : body_std_type(body, "Nullable", &entry, 1);
    break;
  }
  case MS_E_LIST: ty = list_expr(body, expr, expected); break;
  case MS_E_MAP: ty = map_expr(body, expr, expected); break;
  case MS_E_UNARY: ty = body_unary(body, expr, expected); break;
  case MS_E_BINARY: ty = body_binary(body, expr, expected); break;
  case MS_E_LAMBDA: ty = lambda_expr(body, expr, expected); break;
  case MS_E_CALL: ty = body_call(body, expr, expected); break;
  case MS_E_MATCH: ty = body_match(body, expr, expected); break;
  }
  body_set_type(body, expr->id, ty);
  if (expr->kind == MS_E_NAME) body_note_narrowing(body, expr, ty);
  /* A borrow type is a storage type: an expression that reads one out gives the value behind it. */
  const MsTy read = ms_ty_unref(&body->program->types, ty);
  if (read != ty) {
    ms_facts_add_conversion(body->facts, &(MsConversion){expr->id, MS_CONV_DEREF, ty, read});
    /* The node's type is what a reader gets; a narrowed name keeps its declared type, as narrowing left it. */
    if (expr->kind != MS_E_NAME || !body_use_is_narrowed(body, expr)) body_set_type(body, expr->id, read);
    ty = read;
  }
  body_convert(body, expr, ty, stored);
  return ty;
}
