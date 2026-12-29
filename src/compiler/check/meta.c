/* compiler/check/meta.c: compile-time type introspection (@std/meta.ms) refinement, loops, and escape checks. */
#include "compiler/check/check_internal.h"

/* ---- meta type queries ---- */

bool body_is_meta_module(const Body *body) {
  return ms_check_name_is(body->program, body->program->modules.ptr[body->module].id, "@std/meta.ms");
}

bool ms_check_is_meta_module(const MsCheckProgram *program, uint32_t module) {
  return module < program->modules.len && ms_check_name_is(program, program->modules.ptr[module].id, "@std/meta.ms");
}

bool ms_ty_is_meta_non_escapable(const MsTyTable *t, MsTy ty) {
  if (ty == MS_TY_NONE) return false;
  const MsBuiltin b = ms_ty_builtin(t, ty);
  return ms_builtin_is_meta_comptime(b) || b == MS_BUILTIN_CasePayload || b == MS_BUILTIN_CasePartial;
}

bool ms_ty_contains_meta_non_escapable(const MsTyTable *t, MsTy ty) {
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_is_meta_non_escapable(t, ty)) return true;
  for (size_t i = 0; i < ms_ty_arg_count(t, ty); i++) {
    if (ms_ty_contains_meta_non_escapable(t, ms_ty_args(t, ty)[i])) return true;
  }
  for (size_t i = 0; i < ms_ty_param_count(t, ty); i++) {
    if (ms_ty_contains_meta_non_escapable(t, ms_ty_params(t, ty)[i].ty)) return true;
  }
  return ms_ty_result(t, ty) != MS_TY_NONE && ms_ty_contains_meta_non_escapable(t, ms_ty_result(t, ty));
}

static MsTy meta_builtin_type(MsCheckProgram *program, MsBuiltin want, const MsTy *args, size_t count) {
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->kind == MS_SYMBOL_TYPE && sym->ty != MS_TY_NONE && ms_ty_is(&program->types, sym->ty, want)) {
      return resolver_apply(program, sym->ty, args, count);
    }
  }
  return MS_TY_NONE;
}

/* ---- scoped type refinements ---- */

void body_push_type_refine(Body *body, MsTy var, MsTy refined) {
  if (var == MS_TY_NONE || refined == MS_TY_NONE || var == refined) return;
  if (ms_ty_kind(&body->program->types, var) != MS_TY_VARIABLE) return;
  body_type_refine_list_push(&body->type_refines, (BodyTypeRefine){.var = var, .refined = refined});
  body_narrow_list_push(&body->narrowed, (BodyNarrow){.local = SIZE_MAX});
}

void body_push_bound_refine(Body *body, MsTy var, MsTy bound) {
  if (var == MS_TY_NONE || bound == MS_TY_NONE) return;
  MsTyTable *t = &body->program->types;
  if (ms_ty_kind(t, var) != MS_TY_VARIABLE || ms_ty_kind(t, bound) != MS_TY_CONTRACT) return;
  MsTyVariable *rec = ms_ty_variable(t, var);
  if (rec == NULL) return;
  ms_ty_list_push(&rec->bounds, bound);
  body_type_refine_list_push(&body->type_refines, (BodyTypeRefine){.var = var, .added_bound = bound});
  body_narrow_list_push(&body->narrowed, (BodyNarrow){.local = SIZE_MAX});
}

void body_pop_type_refine(Body *body) {
  if (body->type_refines.len == 0) return;
  const BodyTypeRefine top = body->type_refines.ptr[--body->type_refines.len];
  if (top.added_bound != MS_TY_NONE) {
    MsTyVariable *rec = ms_ty_variable(&body->program->types, top.var);
    if (rec != NULL && rec->bounds.len > 0 && rec->bounds.ptr[rec->bounds.len - 1] == top.added_bound) {
      rec->bounds.len--;
    }
  }
}

MsTy body_apply_refine(Body *body, MsTy ty) {
  if (ty == MS_TY_NONE || body->type_refines.len == 0) return ty;
  MsTyTable *t = &body->program->types;
  for (size_t i = 0; i < body->type_refines.len; i++) {
    const BodyTypeRefine *r = &body->type_refines.ptr[i];
    if (r->refined == MS_TY_NONE) continue;
    if (!ms_ty_has_variable(t, ty)) break;
    ty = ms_ty_subst(t, ty, &r->var, &r->refined, 1);
  }
  return ty;
}

/* ---- fresh type variable creation with structural bound inheritance ---- */

static void add_prelude_bound(Body *body, MsTyVariable *rec, const char *name) {
  const MsSymbolId id = resolver_prelude_symbol(body->program, ms_check_intern(body->program, name));
  if (id == 0) return;
  const MsTy b = body->program->symbols.ptr[id].ty;
  for (size_t i = 0; i < rec->bounds.len; i++) if (rec->bounds.ptr[i] == b) return;
  ms_ty_list_push(&rec->bounds, b);
}

static bool owner_parts_satisfy(Body *body, MsTy owner, MsProperty prop) {
  const MsTyTable *t = &body->program->types;
  if (owner == MS_TY_NONE || ms_ty_is_invalid(t, owner)) return false;
  if (ms_ty_kind(t, owner) == MS_TY_VARIABLE) return ms_check_property(body->program, owner, prop);
  const MsDef *def = body_def(body, owner);
  if (def == NULL) return ms_check_property(body->program, owner, prop);
  for (size_t i = 0; i < def->fields.len; i++) {
    if (!ms_check_property(body->program, ms_check_part_type(body->program, owner, def, def->fields.ptr[i].ty), prop)) return false;
  }
  for (size_t c = 0; c < def->cases.len; c++) {
    for (size_t f = 0; f < def->cases.ptr[c].fields.len; f++) {
      if (!ms_check_property(body->program, ms_check_part_type(body->program, owner, def, def->cases.ptr[c].fields.ptr[f].ty), prop)) return false;
    }
  }
  return true;
}

static MsTy meta_fresh_var(Body *body, MsName name, MsPos pos, MsTy owner, bool force_hashable, bool force_clonable, bool inherit_hashable) {
  MsCheckProgram *p = body->program;
  const MsTy var = ms_ty_variable_new(&p->types, name, ms_check_unique_id(p, "meta"));
  MsTyVariable *rec = ms_ty_variable(&p->types, var);
  rec->module = body->module;
  rec->offset = pos.offset;
  rec->meta_owner = owner;
  if (force_hashable) {
    add_prelude_bound(body, rec, "Hashable");
    add_prelude_bound(body, rec, "Equal");
  }
  if (force_clonable) add_prelude_bound(body, rec, "Clonable");
  if (owner != MS_TY_NONE) {
    if (owner_parts_satisfy(body, owner, MS_PROPERTY_DATA)) add_prelude_bound(body, rec, "Data");
    if (owner_parts_satisfy(body, owner, MS_PROPERTY_CLONABLE)) add_prelude_bound(body, rec, "Clonable");
    if (owner_parts_satisfy(body, owner, MS_PROPERTY_EQUAL)) add_prelude_bound(body, rec, "Equal");
    if (inherit_hashable && owner_parts_satisfy(body, owner, MS_PROPERTY_HASHABLE)) add_prelude_bound(body, rec, "Hashable");
  }
  return var;
}

/* ---- match type_of[T]() arm binding & refinement ---- */

bool body_meta_is_typeinfo_match(const Body *body, MsTy scrutinee) {
  const MsTyTable *t = &body->program->types;
  return scrutinee != MS_TY_NONE && ms_ty_is(t, scrutinee, MS_BUILTIN_TypeInfo) && ms_ty_arg_count(t, scrutinee) == 1;
}

bool body_meta_field_is_type_arg(const Body *body, const MsTyCase *kase, uint32_t at) {
  return kase != NULL && at < kase->fields.len && ms_ty_is(&body->program->types, kase->fields.ptr[at].ty, MS_BUILTIN_TypeArg);
}

MsTy body_meta_bind_type_arg(Body *body, MsTy scrutinee, const MsTyCase *kase, uint32_t at, MsArmBinding ab) {
  MsCheckProgram *p = body->program;
  const MsTy owner = ms_ty_args(&p->types, scrutinee)[0];
  const MsSpan cname = ms_check_span(p, kase->name);
  const bool force_hash = (ms_span_is_text(cname, "Map") && at == 0) || ms_span_is_text(cname, "Set");
  const bool force_clone = ms_span_is_text(cname, "Shared");
  const bool inherit_hash = ms_span_is_text(cname, "Optional") || ms_span_is_text(cname, "Array");
  const MsTy var = meta_fresh_var(body, ab.name, ab.pos, owner, force_hash, force_clone, inherit_hash);
  body_set_type(body, ab.id, var);
  body_set_ref(body, ab.id, (MsRef){.kind = MS_REF_TYPE});
  if (ab.name != MS_NAME_EMPTY && !ms_check_name_is(p, ab.name, "_")) {
    ms_name_list_push(&body->resolver.names, ab.name);
    ms_ty_list_push(&body->resolver.types, var);
  }
  return var;
}

void body_meta_refine_arm(Body *body, MsTy scrutinee, const MsTyCase *kase, const MsTy *type_args, uint32_t ntype_args) {
  if (kase == NULL || !body_meta_is_typeinfo_match(body, scrutinee)) return;
  MsCheckProgram *p = body->program;
  MsTyTable *t = &p->types;
  const MsTy target = ms_ty_args(t, scrutinee)[0];
  if (ms_ty_kind(t, target) != MS_TY_VARIABLE) return;
  const MsSpan cname = ms_check_span(p, kase->name);
  MsTy refined = MS_TY_NONE;
  if (ms_span_is_text(cname, "Void")) refined = body_primitive(body, MS_BUILTIN_Void);
  else if (ms_span_is_text(cname, "Bool")) refined = body_primitive(body, MS_BUILTIN_Bool);
  else if (ms_span_is_text(cname, "String")) refined = body_primitive(body, MS_BUILTIN_String);
  else if (ms_span_is_text(cname, "Bytes")) refined = body_std_type(body, "Bytes", NULL, 0);
  else if (ms_span_is_text(cname, "Optional") && ntype_args >= 1) refined = body_std_type(body, "Nullable", type_args, 1);
  else if (ms_span_is_text(cname, "List") && ntype_args >= 1) refined = body_std_type(body, "List", type_args, 1);
  else if (ms_span_is_text(cname, "Array") && ntype_args >= 1) {
    const MsTy len_var = ms_ty_variable_new(t, ms_check_intern(p, "N"), ms_check_unique_id(p, "arrlen"));
    const MsName arr_name = ms_check_intern(p, "Array");
    const MsTy args[2] = {type_args[0], len_var};
    refined = ms_ty_intern(t, &(MsTyDesc){.name = arr_name, .id = arr_name, .kind = MS_TY_TYPE, .builtin = MS_BUILTIN_Array, .args = args, .arg_count = 2});
  } else if (ms_span_is_text(cname, "Map") && ntype_args >= 2) refined = body_std_type(body, "Map", type_args, 2);
  else if (ms_span_is_text(cname, "Set") && ntype_args >= 1) refined = body_std_type(body, "Set", type_args, 1);
  else if (ms_span_is_text(cname, "Shared") && ntype_args >= 1) refined = meta_builtin_type(p, MS_BUILTIN_Shared, type_args, 1);
  if (refined != MS_TY_NONE) body_push_type_refine(body, target, refined);
}

/* ---- if info.is[U]() / info.implements[I]() narrowing ---- */

static const MsCall *find_call_fact(const Body *body, MsNode id) {
  for (size_t i = body->facts->calls.len; i > 0; i--) {
    if (body->facts->calls.ptr[i - 1].node == id) return &body->facts->calls.ptr[i - 1];
  }
  return NULL;
}

void body_narrow_meta_cond(Body *body, const MsExpr *cond, bool truth) {
  if (!truth || cond == NULL || cond->kind != MS_E_CALL || cond->u.call.args.len != 0) return;
  const MsExpr *callee = cond->u.call.callee;
  if (callee == NULL || callee->kind != MS_E_APPLY || callee->u.apply.types.len != 1) return;
  const MsExpr *member = callee->u.apply.left;
  if (member == NULL || member->kind != MS_E_MEMBER) return;
  const MsTy recv = ms_facts_type(body->facts, member->u.member.left->id);
  const MsTyTable *t = &body->program->types;
  if (!body_meta_is_typeinfo_match(body, recv)) return;
  const MsTy target = ms_ty_args(t, recv)[0];
  if (ms_ty_kind(t, target) != MS_TY_VARIABLE) return;
  const MsCall *call = find_call_fact(body, cond->id);
  if (call == NULL || call->type_arg_count == 0) return;
  const MsTy arg = call->type_args[call->type_arg_count - 1];
  if (arg == MS_TY_NONE || ms_ty_is_invalid(t, arg)) return;
  if (ms_check_name_is(body->program, member->u.member.name, "is")) {
    body_push_type_refine(body, target, arg);
  } else if (ms_check_name_is(body->program, member->u.member.name, "implements") && ms_ty_kind(t, arg) == MS_TY_CONTRACT) {
    body_push_bound_refine(body, target, arg);
  }
}

/* ---- for f in rec.fields() / for c in en.cases() ---- */

MsTy body_meta_for_enter(Body *body, const MsStmt *stmt, MsTy iterable) {
  MsCheckProgram *p = body->program;
  const MsTyTable *t = &p->types;
  if (iterable == MS_TY_NONE || ms_ty_arg_count(t, iterable) != 1) return MS_TY_NONE;
  const MsTy arg = ms_ty_args(t, iterable)[0];
  if (ms_ty_is(t, iterable, MS_BUILTIN_Fields)) {
    const MsTy owner = ms_ty_is(t, arg, MS_BUILTIN_CasePayload) && ms_ty_arg_count(t, arg) == 1 ? ms_ty_args(t, arg)[0] : arg;
    MsStrBuild tname = ms_strbuild_new();
    ms_check_appendf(p, &tname, "%N.Type", stmt->u.each.name);
    const MsName dotted = ms_names_intern(p->names, ms_strbuild_span(&tname));
    ms_strbuild_free(&tname);
    const MsTy fvar = meta_fresh_var(body, dotted, stmt->pos, owner, false, false, true);
    if (!ms_check_name_is(p, stmt->u.each.name, "_")) {
      ms_name_list_push(&body->resolver.names, dotted);
      ms_ty_list_push(&body->resolver.types, fvar);
    }
    const MsTy fargs[2] = {arg, fvar};
    return meta_builtin_type(p, MS_BUILTIN_Field, fargs, 2);
  }
  if (ms_ty_is(t, iterable, MS_BUILTIN_Cases)) {
    return meta_builtin_type(p, MS_BUILTIN_Case, &arg, 1);
  }
  return MS_TY_NONE;
}

/* ---- call & construction validation + escape checks ---- */

void body_check_meta_construct(Body *body, MsPos pos, MsTy ty) {
  if (body->quiet || body_is_meta_module(body) || ty == MS_TY_NONE) return;
  const MsBuiltin b = ms_ty_builtin(&body->program->types, ty);
  if (ms_builtin_is_meta_comptime(b) || ms_builtin_is_meta_partial(b) || b == MS_BUILTIN_CasePayload) {
    body_reportf(body, pos, MS_CHECK_TYPE, "%T cannot be constructed directly; obtain it from type_of[T](), rec.partial(), or c.partial()", ty);
  }
}

void body_check_meta_call(Body *body, const MsExpr *call, const Target *tgt, const MsTy *bound, size_t nvars) {
  if (body->quiet || body_is_meta_module(body)) return;
  const MsTyTable *t = &body->program->types;
  if (tgt->ref.kind == MS_REF_NATIVE && tgt->ref.owner != MS_TY_NONE && ms_ty_is(t, tgt->ref.owner, MS_BUILTIN_TypeInfo) &&
      call->u.call.callee != NULL) {
    const MsExpr *m = call->u.call.callee->kind == MS_E_APPLY ? call->u.call.callee->u.apply.left : call->u.call.callee;
    if (m != NULL && m->kind == MS_E_MEMBER && ms_check_name_is(body->program, m->u.member.name, "implements") &&
        nvars >= 1 && bound[0] != MS_TY_NONE && !ms_ty_is_invalid(t, bound[0]) && ms_ty_kind(t, bound[0]) != MS_TY_CONTRACT) {
      body_reportf(body, call->pos, MS_CHECK_TYPE, "implements[%T]() requires an interface type, found %T; use is[%T]() to check for a concrete type",
                   bound[0], bound[0], bound[0]);
    }
  }
}

void body_check_meta_escape_decl(Body *body, const MsDecl *decl) {
  if (body->quiet || body_is_meta_module(body)) return;
  const MsTyTable *t = &body->program->types;
  const MsSymbolId sid = ms_check_decl_symbol(body->program, body->module, decl->id);
  const MsSymbol *sym = sid != 0 ? &body->program->symbols.ptr[sid] : NULL;
  if (decl->kind == MS_D_TYPE && sym != NULL && sym->ty != MS_TY_NONE) {
    const MsDef *def = body_def(body, sym->ty);
    for (size_t i = 0; def != NULL && i < def->fields.len; i++) {
      const MsTy fty = def->fields.ptr[i].ty;
      if (ms_ty_contains_meta_non_escapable(t, fty)) {
        const MsPos pos = i < decl->u.type.fields.len ? decl->u.type.fields.ptr[i]->pos : decl->pos;
        body_reportf(body, pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be stored in a type field; extract plain values like String or UInt instead", fty);
      }
    }
  } else if (decl->kind == MS_D_ENUM && sym != NULL && sym->ty != MS_TY_NONE) {
    const MsDef *def = body_def(body, sym->ty);
    for (size_t c = 0; def != NULL && c < def->cases.len; c++) {
      for (size_t f = 0; f < def->cases.ptr[c].fields.len; f++) {
        const MsTy fty = def->cases.ptr[c].fields.ptr[f].ty;
        if (ms_ty_contains_meta_non_escapable(t, fty)) {
          body_reportf(body, decl->pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be stored in an enum case; extract plain values like String or UInt instead", fty);
        }
      }
    }
  } else if (decl->kind == MS_D_FN && sym != NULL && sym->ty != MS_TY_NONE && ms_ty_kind(t, sym->ty) == MS_TY_FUNCTION) {
    for (size_t i = 0; i < ms_ty_param_count(t, sym->ty); i++) {
      const MsTy pty = ms_ty_params(t, sym->ty)[i].ty;
      if (ms_ty_contains_meta_non_escapable(t, pty)) {
        const MsPos pos = i < decl->u.fn.params.len ? decl->u.fn.params.ptr[i]->pos : decl->pos;
        body_reportf(body, pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be passed to a function; call type_of[T]() inside the function instead", pty);
      }
    }
    const MsTy rty = ms_ty_result(t, sym->ty);
    if (rty != MS_TY_NONE && ms_ty_contains_meta_non_escapable(t, rty)) {
      body_reportf(body, decl->pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be returned from a function; extract plain values like String or UInt instead", rty);
    }
  } else if (decl->kind == MS_D_CONST && sym != NULL && sym->ty != MS_TY_NONE && ms_ty_contains_meta_non_escapable(t, sym->ty)) {
    body_reportf(body, decl->pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be stored in a const; extract a plain value like String or UInt instead", sym->ty);
  }
}

void body_check_meta_escape_method(Body *body, const MsMethod *method) {
  if (body->quiet || body_is_meta_module(body)) return;
  const MsMethodEntry *e = ms_check_method_at(body->program, body->module, method->id);
  if (e == NULL || ms_ty_kind(&body->program->types, e->ty) != MS_TY_FUNCTION) return;
  const MsTyTable *t = &body->program->types;
  for (size_t i = 0; i < ms_ty_param_count(t, e->ty); i++) {
    const MsTy pty = ms_ty_params(t, e->ty)[i].ty;
    if (ms_ty_contains_meta_non_escapable(t, pty)) {
      const MsPos pos = i < method->func.params.len ? method->func.params.ptr[i]->pos : method->pos;
      body_reportf(body, pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be passed to a method; call type_of[T]() inside the method instead", pty);
    }
  }
  const MsTy rty = ms_ty_result(t, e->ty);
  if (rty != MS_TY_NONE && ms_ty_contains_meta_non_escapable(t, rty)) {
    body_reportf(body, method->pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be returned from a method; extract plain values like String or UInt instead", rty);
  }
}

void body_check_meta_container(Body *body, MsPos pos, MsTy ty) {
  if (body->quiet || body_is_meta_module(body) || ty == MS_TY_NONE) return;
  const MsTyTable *t = &body->program->types;
  const MsBuiltin outer = ms_ty_builtin(t, ty);
  if (ms_builtin_is_meta_comptime(outer) || ms_builtin_is_meta_partial(outer) || outer == MS_BUILTIN_CasePayload || outer == MS_BUILTIN_Ref) return;
  if (outer == MS_BUILTIN_Nullable && ms_ty_arg_count(t, ty) == 1 && ms_ty_is(t, ms_ty_unref(t, ms_ty_args(t, ty)[0]), MS_BUILTIN_CasePayload)) return;
  for (size_t i = 0; i < ms_ty_arg_count(t, ty); i++) {
    if (ms_ty_contains_meta_non_escapable(t, ms_ty_args(t, ty)[i])) {
      body_reportf(body, pos, MS_CHECK_TYPE, "compile-time meta type %T cannot be stored in %T; extract plain values like String or UInt instead", ms_ty_args(t, ty)[i], ty);
      return;
    }
  }
}
