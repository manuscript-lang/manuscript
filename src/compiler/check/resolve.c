/* compiler/check/resolve.c: prelude/type resolution, declaration type variables, signatures, and finiteness checks. */
#include "abi/prelude.h"
#include "base/cstr.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/walk.h"

/* ---- prelude & written type resolution ---- */

static const char *const PRELUDE_MODULES[] = {"@std/core.ms", "@std/collections/collections.ms", "@std/collections/map.ms", "@std/collections/set.ms"};

void ms_check_index_prelude(MsCheckProgram *program) {
  const size_t count = MS_COUNT_OF(PRELUDE_MODULES);
  const MsModuleInfo *mods[4] = {NULL, NULL, NULL, NULL};
  for (size_t at = 0; at < count; at++) {
    const MsName file = ms_names_intern(program->names, ms_span_of_text(PRELUDE_MODULES[at]));
    for (uint32_t i = 0; i < program->modules.len; i++) {
      if (program->modules.ptr[i].id == file) mods[at] = &program->modules.ptr[i];
    }
  }
  for (size_t i = 0; i < MS_PRELUDE_TYPE_COUNT; i++) {
    const MsName name = ms_names_intern(program->names, ms_span_of_text(MS_PRELUDE_TYPES[i]));
    for (size_t at = 0; at < count; at++) {
      if (mods[at] == NULL) continue;
      const MsSymbolId *sym = ms_scope_get(&mods[at]->scope, name);
      if (sym != NULL) { ms_scope_put(&program->prelude_types, name, *sym); break; }
    }
  }
  if (mods[0] != NULL) {
    static const char *const CORE_FNS[] = {"print", "ok_or"};
    for (size_t i = 0; i < 2; i++) {
      const MsName name = ms_names_intern(program->names, ms_span_of_text(CORE_FNS[i]));
      const MsSymbolId *sym = ms_scope_get(&mods[0]->scope, name);
      if (sym != NULL) ms_scope_put(&program->prelude_values, name, *sym);
    }
  }
  if (mods[1] != NULL) {
    const MsSymbolId *sym = ms_scope_get(&mods[1]->scope, ms_names_intern(program->names, ms_span_of_text("range")));
    if (sym != NULL) ms_scope_put(&program->prelude_values, ms_names_intern(program->names, ms_span_of_text("..")), *sym);
  }
}

void resolver_init(Resolver *resolver, MsCheckProgram *program, uint32_t module) {
  *resolver = (Resolver){.program = program, .module = module, .report = true};
}

void resolver_free(Resolver *resolver) {
  ms_name_list_free(&resolver->names);
  ms_ty_list_free(&resolver->types);
}

void resolver_enter_symbol(Resolver *resolver, const MsSymbol *symbol) {
  const MsTypeParams params = ms_check_decl_type_params(symbol->decl);
  for (uint32_t i = 0; i < params.len && i < symbol->var_count; i++) {
    ms_name_list_push(&resolver->names, params.ptr[i]->name);
    ms_ty_list_push(&resolver->types, resolver->program->symbol_vars.ptr[symbol->var_at + i]);
  }
}

MsTy resolver_primitive(MsCheckProgram *program, MsBuiltin builtin) {
  const MsBuiltin same = builtin == MS_BUILTIN_Int64 ? MS_BUILTIN_Int : builtin == MS_BUILTIN_Float64 ? MS_BUILTIN_Float
                       : builtin == MS_BUILTIN_UInt ? MS_BUILTIN_UInt64 : builtin;
  const MsName name = ms_names_intern(program->names, ms_span_of_text(ms_builtin_name(same)));
  return ms_ty_intern(&program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_PRIMITIVE, .builtin = same});
}

MsSymbolId resolver_prelude_symbol(const MsCheckProgram *program, MsName name) {
  const MsSymbolId *sym = ms_scope_get(&program->prelude_types, name);
  return sym != NULL ? *sym : 0;
}

static MsSymbolId find_symbol(const Resolver *resolver, MsName name, bool *known) {
  const MsCheckProgram *program = resolver->program;
  const MsModuleInfo *mod = &program->modules.ptr[resolver->module];
  const MsSpan text = ms_names_span(program->names, name);
  size_t dot = 0;
  if (ms_span_find_byte(text, '.', &dot) && dot > 0 && dot + 1 < text.len) {
    const MsName ns = ms_names_intern(program->names, ms_span_of(text.ptr, dot));
    const MsName member = ms_names_intern(program->names, ms_span_of(text.ptr + dot + 1, text.len - dot - 1));
    uint32_t target = 0;
    if (ms_check_namespace_target(program, resolver->module, ns, &target)) {
      const MsSymbolId sym = ms_check_namespace_symbol(program, target, member);
      if (sym != 0 && program->symbols.ptr[sym].kind != MS_SYMBOL_FN) return sym;
      return 0;
    }
    *known = true;
    return 0;
  }
  const MsSymbolId *own = ms_scope_get(&mod->scope, name);
  if (own != NULL && program->symbols.ptr[*own].kind != MS_SYMBOL_FN) return *own;
  const MsSymbolId *imp = ms_scope_get(&mod->imports, name);
  if (imp != NULL) { *known = false; return *imp != 0 && program->symbols.ptr[*imp].kind != MS_SYMBOL_FN ? *imp : 0; }
  return resolver_prelude_symbol(program, name);
}

static MsSpan type_habit(MsSpan name) {
  static const struct { const char *habit, *builtin; } TABLE[] = {
      {"Integer", "Int"}, {"long", "Int"}, {"Long", "Int"}, {"i64", "Int"}, {"int64", "Int"},
      {"number", "Int"}, {"Number", "Int"}, {"double", "Float"}, {"Double", "Float"}, {"f64", "Float"},
      {"float64", "Float"}, {"str", "String"}, {"Str", "String"}, {"string", "String"}, {"char", "String"},
      {"Char", "String"}, {"Text", "String"}, {"boolean", "Bool"}, {"Boolean", "Bool"}, {"bool", "Bool"},
      {"void", "Void"}, {"None", "Void"}, {"NoneType", "Void"}, {"Vec", "List"}, {"Vector", "List"},
      {"Array", "List"}, {"ArrayList", "List"}, {"array", "List"}, {"Dict", "Map"}, {"Dictionary", "Map"},
      {"HashMap", "Map"}, {"dict", "Map"}, {"TreeMap", "Map"}, {"HashSet", "Set"}, {"TreeSet", "Set"}};
  for (size_t i = 0; i < MS_COUNT_OF(TABLE); i++) if (ms_span_is_text(name, TABLE[i].habit)) return ms_span_of_text(TABLE[i].builtin);
  return (MsSpan){0};
}

static bool did_you_mean(const Resolver *resolver, MsSpan name, MsStrBuild *text) {
  static const char *const PRIMITIVES[] = {"Int", "Int8", "Int16", "Int32", "Int64", "UInt8", "UInt16",
                                           "UInt32", "UInt64", "UInt", "Float", "Float32", "Float64", "Bool", "String", "Void"};
  const MsCheckProgram *program = resolver->program;
  MsSpanList cand = {0};
  for (size_t i = 0; i < resolver->names.len; i++) ms_span_list_push(&cand, ms_names_span(program->names, resolver->names.ptr[i]));
  for (size_t i = 0; i < MS_COUNT_OF(PRIMITIVES); i++) ms_span_list_push(&cand, ms_span_of_text(PRIMITIVES[i]));
  for (size_t i = 0; i < MS_PRELUDE_TYPE_COUNT; i++) if (!ms_cstr_equal(MS_PRELUDE_TYPES[i], "Nullable")) ms_span_list_push(&cand, ms_span_of_text(MS_PRELUDE_TYPES[i]));
  const MsModuleInfo *mod = &program->modules.ptr[resolver->module];
  const MsScope *scopes[2] = {&mod->scope, &mod->imports};
  for (size_t at = 0; at < 2; at++) {
    size_t cur = 0;
    MsName key = 0;
    MsSymbolId *id = NULL;
    while (ms_scope_next(scopes[at], &cur, &key, &id)) if (*id != 0 && program->symbols.ptr[*id].kind == MS_SYMBOL_TYPE) {
      ms_span_list_push(&cand, ms_names_span(program->names, key));
    }
  }
  const bool found = ms_suggest_did_you_mean(text, name, &cand);
  ms_span_list_free(&cand);
  return found;
}

static MsPos import_point(MsSpan source) {
  size_t offset = 0;
  uint32_t line = 1;
  while (offset + 1 < source.len && source.ptr[offset] == '/' && source.ptr[offset + 1] == '/') {
    while (offset < source.len && source.ptr[offset] != '\n') offset++;
    offset += offset < source.len ? 1 : 0;
    line++;
  }
  if (line == 1 || offset >= source.len || source.ptr[offset] != '\n') return (MsPos){.offset = 0, .line = 1, .column = 1};
  while (offset < source.len && source.ptr[offset] == '\n') { offset++; line++; }
  return (MsPos){.offset = (uint32_t)offset, .line = line, .column = 1};
}

static void report_unknown(const Resolver *resolver, const MsTypeRef *type) {
  MsCheckProgram *program = resolver->program;
  if (ms_check_imported_from_missing(program, resolver->module, type->name)) return;
  MsStrBuild text = ms_strbuild_new(), stmt = ms_strbuild_new(), mp = ms_strbuild_new();
  const MsSpan name = ms_names_span(program->names, type->name), habit = type_habit(name);
  ms_strbuild_append_text(&text, "unknown type ");
  ms_strbuild_append(&text, name);
  if (ms_std_exporter(program, name, true, &mp)) {
    ms_check_appendf(program, &text, "; add: import %S from \"%S\"", name, ms_strbuild_span(&mp));
    ms_check_appendf(program, &stmt, "import %S from \"%S\"\n", name, ms_strbuild_span(&mp));
  } else if (ms_span_is_text(name, "Callable") || ms_span_is_text(name, "Function") || ms_span_is_text(name, "Func") || ms_span_is_text(name, "Fn")) {
    ms_strbuild_append_text(&text, "; function types are written fn(Int) Int: parameter types in parentheses, then the result type");
  } else if (ms_span_is_text(name, "Option") || ms_span_is_text(name, "Maybe")) {
    ms_strbuild_append_text(&text, "; an optional type is written T?, e.g. Int? or (fn(Int) Int)?");
  } else if (habit.len != 0) {
    ms_check_appendf(program, &text, "; did you mean '%S'?", habit);
  } else if (!did_you_mean(resolver, name, &text)) {
    ms_check_appendf(program, &text, "; declare it with 'type %S { ... }' / 'enum %S { ... }' / 'interface %S { ... }', declare it as a type parameter, or import it", name, name, name);
  }
  ms_strbuild_free(&mp);
  ms_check_report(program, resolver->module, type->pos, MS_CODE(2001, 2), ms_strbuild_finish(&text));
  if (ms_strbuild_length(&stmt) != 0) {
    const MsPos start = import_point(program->modules.ptr[resolver->module].source);
    ms_check_attach_fix(program, start, start, ms_strbuild_finish(&stmt));
  } else ms_strbuild_free(&stmt);
}

MsTy resolver_apply(MsCheckProgram *program, MsTy base, const MsTy *args, size_t count) {
  if (count == 0) return base;
  const MsTyRow row = *ms_ty_row(&program->types, base);
  return ms_ty_intern(&program->types, &(MsTyDesc){
      .name = row.name, .id = row.id, .kind = (MsTyKind)row.kind, .builtin = (MsBuiltin)row.builtin,
      .def = row.def, .args = args, .arg_count = (uint32_t)count});
}

static void append_sketch(MsStrBuild *out, MsSpan name, size_t arity) {
  ms_strbuild_append(out, name);
  if (arity == 0) { ms_strbuild_append_text(out, " with no type arguments"); return; }
  ms_strbuild_append_text(out, "[");
  for (size_t i = 0; i < arity; i++) ms_strbuild_printf(out, "%sT%zu", i == 0 ? "" : ", ", i + 1);
  ms_strbuild_append_text(out, "]");
}

static void report_unsatisfied(MsCheckProgram *program, uint32_t module, MsPos pos, MsTy applied) {
  const MsTyRow *row = ms_ty_row(&program->types, applied);
  const MsDef *def = row->def == 0 ? NULL : ms_defs_get(&program->defs, row->def);
  const MsTy *args = ms_ty_args(&program->types, applied);
  for (size_t i = 0; def != NULL && i < def->variables.len && i < row->arg_count; i++) {
    MsString why = ms_string_empty();
    MsCode code = MS_CHECK_TYPE;
    if (args[i] != MS_TY_NONE && !ms_ty_is_invalid(&program->types, args[i]) &&
        !ms_check_bounds_hold_with(program, def->variables.ptr[i], args[i], def->variables.ptr, args, def->variables.len,
                                   "use a type that implements it", &why, &code)) {
      ms_check_report(program, module, pos, code, why);
    }
  }
}

void ms_check_flush_pending_bounds(MsCheckProgram *program) {
  for (size_t i = 0; i < program->pending_bounds.len; i++) {
    report_unsatisfied(program, program->pending_bounds.ptr[i].module, program->pending_bounds.ptr[i].pos, program->pending_bounds.ptr[i].ty);
  }
  program->pending_bounds.len = 0;
  for (size_t i = 0; i < program->pending_defaults.len; i++) {
    const MsPendingDefault pd = program->pending_defaults.ptr[i];
    const MsTyVariable *rec = ms_ty_variable(&program->types, pd.owner);
    for (size_t at = 0; rec != NULL && at < rec->bounds.len; at++) {
      const MsTy b = ms_ty_subst(&program->types, rec->bounds.ptr[at], &pd.owner, &pd.variable, 1);
      if (!ms_check_implements(program, pd.variable, b)) {
        MsStrBuild text = ms_strbuild_new();
        const MsCode code = ms_check_unsatisfied_message(program, pd.variable, b, "choose a default that already implements it", &text);
        ms_check_report(program, pd.module, pd.pos, code, ms_strbuild_finish(&text));
      }
    }
  }
  program->pending_defaults.len = 0;
}

/* A type argument. Written `&T` it is the borrow type, except straight under the `?` or `!` of a signature's own
 * type: `&T?` as a result or parameter is the `&` of that position, not a stored borrow. */
static MsTy resolver_argument(Resolver *resolver, const MsTypeRef *arg, bool position) {
  const uint32_t depth = resolver->arg_depth;
  resolver->arg_depth = position ? depth : depth + 1;
  const MsTy ty = resolver_type(resolver, arg);
  resolver->arg_depth = depth;
  return arg->is_ref && !position && ty != MS_TY_NONE ? ms_ty_ref(&resolver->program->types, resolver->program->names, ty) : ty;
}

static MsTy apply(Resolver *resolver, MsTy base, const MsTypeRef *type) {
  MsTyList args = {0};
  MsCheckProgram *program = resolver->program;
  const MsBuiltin outer = ms_ty_builtin(&program->types, base);
  const bool position = resolver->arg_depth == 0 && !resolver->stored && (outer == MS_BUILTIN_Nullable || outer == MS_BUILTIN_Result);
  for (uint32_t i = 0; i < type->args.len; i++) ms_ty_list_push(&args, resolver_argument(resolver, type->args.ptr[i], position));
  const uint32_t at = ms_ty_row(&program->types, base)->def;
  const MsDef *def = at == 0 ? NULL : ms_defs_get(&program->defs, at);
  const size_t arity = def == NULL ? 0 : def->variables.len;
  size_t required = 0;
  for (size_t i = 0; i < arity; i++) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, def->variables.ptr[i]);
    required = rec != NULL && rec->default_ty == MS_TY_NONE ? i + 1 : required;
  }
  for (size_t i = args.len; def != NULL && (args.len != 0 || (arity != 0 && required == 0)) && i < arity; i++) {
    const MsTyVariable *rec = ms_ty_variable(&program->types, def->variables.ptr[i]);
    if (rec == NULL || rec->default_ty == MS_TY_NONE) break;
    ms_ty_list_push(&args, ms_ty_subst(&program->types, rec->default_ty, def->variables.ptr, args.ptr, args.len));
  }
  if (resolver->report && args.len != arity) {
    const MsSpan name = ms_names_span(program->names, ms_ty_row(&program->types, base)->name);
    MsStrBuild text = ms_strbuild_new();
    if (required < arity) ms_check_appendf(program, &text, "%S takes %zu to %zu type arguments, found %zu; write ", name, required, arity, (size_t)type->args.len);
    else ms_check_appendf(program, &text, "%S requires %zu type arguments, found %zu; write ", name, arity, (size_t)type->args.len);
    append_sketch(&text, name, arity);
    ms_check_report(program, resolver->module, type->pos, MS_CODE(3000, 20), ms_strbuild_finish(&text));
  }
  MsTy applied = args.len == arity ? resolver_apply(program, base, args.ptr, args.len) : base;
  if (args.len != arity) {
    const MsTyRow row = *ms_ty_row(&program->types, base);
    applied = ms_ty_intern(&program->types, &(MsTyDesc){.name = row.name, .id = row.id, .kind = (MsTyKind)row.kind, .builtin = (MsBuiltin)row.builtin, .def = row.def});
  }
  if (resolver->report && args.len == arity && arity != 0) {
    if (program->stage == MS_STAGE_DECLARATIONS) ms_pending_bound_list_push(&program->pending_bounds, (MsPendingBound){resolver->module, type->pos, applied});
    else report_unsatisfied(program, resolver->module, type->pos, applied);
  }
  ms_ty_list_free(&args);
  return applied;
}

static void resolve_alias(Resolver *resolver, MsSymbol *symbol) {
  MsCheckProgram *program = resolver->program;
  const MsDecl *decl = symbol->decl;
  if (symbol->alias_state == 2) return;
  if (symbol->alias_state == 1) {
    ms_check_reportf(program, resolver->module, decl->pos, MS_CODE(2002, 0),
                     "type alias %N refers to itself; an alias names another type, so break the cycle with a type or enum", decl->u.alias.name);
    return;
  }
  symbol->alias_state = 1;
  if (decl->u.alias.targets.len == 1) {
    const size_t mark = resolver->names.len;
    resolver_enter_symbol(resolver, symbol);
    const bool allowed = resolver->allow_type_set;
    resolver->allow_type_set = true;
    symbol->ty = resolver_type(resolver, decl->u.alias.targets.ptr[0]);
    if (ms_span_is_text(ms_names_span(program->names, program->modules.ptr[symbol->module].id), "@std/c.ms")) {
      const MsSpan aname = ms_names_span(program->names, decl->u.alias.name);
#if defined(_WIN32)
      if (ms_span_is_text(aname, "CLong")) symbol->ty = resolver_primitive(program, MS_BUILTIN_Int32);
      else if (ms_span_is_text(aname, "CULong")) symbol->ty = resolver_primitive(program, MS_BUILTIN_UInt32);
#endif
#if defined(__linux__) && defined(__aarch64__)
      if (ms_span_is_text(aname, "CChar")) symbol->ty = resolver_primitive(program, MS_BUILTIN_UInt8);
#endif
      (void)aname;
    }
    resolver->allow_type_set = allowed;
    ms_name_list_truncate(&resolver->names, mark);
    ms_ty_list_truncate(&resolver->types, mark);
    symbol->alias_state = 2;
    return;
  }
  MsTyList members = {0};
  for (uint32_t i = 0; i < decl->u.alias.targets.len; i++) {
    const bool allowed = resolver->allow_type_set;
    resolver->allow_type_set = true;
    ms_ty_list_push(&members, resolver_type(resolver, decl->u.alias.targets.ptr[i]));
    resolver->allow_type_set = allowed;
  }
  symbol->ty = ms_ty_intern(&program->types, &(MsTyDesc){.name = decl->u.alias.name, .id = decl->u.alias.name, .kind = MS_TY_CONTRACT,
                                                         .builtin = MS_BUILTIN_TypeSet, .args = members.ptr, .arg_count = (uint32_t)members.len});
  symbol->alias_state = 2;
  ms_ty_list_free(&members);
}

static MsTy named_type(Resolver *resolver, const MsTypeRef *type, MsSymbolId *alias_out) {
  MsCheckProgram *program = resolver->program;
  const MsSpan text = ms_names_span(program->names, type->name);
  if (ms_span_is_text(text, "Self")) return resolver->self;
  for (size_t i = resolver->names.len; i > 0; i--) if (resolver->names.ptr[i - 1] == type->name) return resolver->types.ptr[i - 1];
  const MsBuiltin prim = ms_builtin_primitive(text);
  if (prim != MS_BUILTIN_NONE) return resolver_primitive(program, prim);
  bool known = false;
  const MsSymbolId sym = find_symbol(resolver, type->name, &known);
  if (sym != 0 && program->symbols.ptr[sym].kind == MS_SYMBOL_ALIAS) {
    MsSymbol *alias = &program->symbols.ptr[sym];
    *alias_out = sym;
    if (alias->ty == MS_TY_NONE && alias->module == resolver->module) resolve_alias(resolver, alias);
    if (alias->ty == MS_TY_NONE) return alias->ty;
    if (ms_ty_builtin(&program->types, alias->ty) == MS_BUILTIN_TypeSet) {
      if (!resolver->allow_type_set && resolver->report) {
        ms_check_reportf(program, resolver->module, type->pos, MS_CODE(3000, 18),
                         "%N is a type set, which constrains a type parameter and has no values; write fn f[T %N](...) or use one of its members",
                         type->name, type->name);
        return MS_TY_NONE;
      }
      return alias->ty;
    }
    MsTyList args = {0};
    for (uint32_t i = 0; i < type->args.len; i++) ms_ty_list_push(&args, resolver_argument(resolver, type->args.ptr[i], false));
    MsTy res = MS_TY_NONE;
    if (args.len == alias->var_count) res = ms_ty_subst(&program->types, alias->ty, program->symbol_vars.ptr + alias->var_at, args.ptr, args.len);
    else if (resolver->report) {
      MsStrBuild msg = ms_strbuild_new();
      ms_check_appendf(program, &msg, "alias %N takes %u type arguments, found %zu; write ", type->name, alias->var_count, args.len);
      append_sketch(&msg, ms_names_span(program->names, type->name), alias->var_count);
      ms_check_report(program, resolver->module, type->pos, MS_CODE(3000, 20), ms_strbuild_finish(&msg));
    }
    ms_ty_list_free(&args);
    return res;
  }
  if (sym != 0) return apply(resolver, program->symbols.ptr[sym].ty, type);
  if (!known && resolver->report) report_unknown(resolver, type);
  return MS_TY_NONE;
}

MsTy resolver_bound(Resolver *resolver, const MsTypeRef *bound) {
  MsCheckProgram *program = resolver->program;
  const bool allowed = resolver->allow_type_set;
  resolver->allow_type_set = true;
  const MsTy resolved = resolver_type(resolver, bound);
  resolver->allow_type_set = allowed;
  const MsTyKind kind = resolved == MS_TY_NONE ? MS_TY_INVALID : ms_ty_kind(&program->types, resolved);
  if (kind == MS_TY_CONTRACT || resolved == MS_TY_NONE || !resolver->report) return resolved;
  ms_check_reportf(program, resolver->module, bound->pos, kind == MS_TY_VARIABLE ? MS_CODE(3000, 18) : MS_CHECK_TYPE,
                   kind == MS_TY_VARIABLE
                       ? "a bound must be an interface, but %N resolves to a type parameter; rename the type parameter or name an interface"
                       : "a bound must be an interface; write [T SomeInterface], where SomeInterface is declared with 'interface'",
                   bound->name);
  return MS_TY_NONE;
}

void resolver_params(Resolver *resolver, MsParams params, MsTyParamList *out) {
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    for (uint32_t before = 0; resolver->report && before < i; before++) {
      if (params.ptr[before]->name == p->name) {
        ms_check_reportf(resolver->program, resolver->module, p->pos, MS_CODE(3000, 18),
                         "duplicate parameter or field %N; each name may appear once, so rename one", p->name);
        break;
      }
    }
    MsTy ty = p->ty != NULL ? resolver_type(resolver, p->ty) : MS_TY_NONE;
    /* A field or case payload written `&T` keeps a borrow. */
    if (resolver->stored && ty != MS_TY_NONE && p->ty->is_ref) ty = ms_ty_ref(&resolver->program->types, resolver->program->names, ty);
    const uint8_t flags = (uint8_t)((p->is_mutable ? MS_PARAM_VAR : 0) | (p->moving ? MS_PARAM_MOVE : 0) | (p->holding ? MS_PARAM_HOLD : 0));
    ms_ty_param_list_push(out, (MsTyParam){.name = p->name, .ty = ty, .flags = ms_ty_param_flags(&resolver->program->types, flags, ty)});
  }
}

enum { MAX_DECLARED_PARAMS = 32, MAX_FUNCTION_TYPE_PARAMS = 16 };

/* Outside `extern type` an array holds plain values: sized numbers, Float, Bool and other arrays. */
static bool plain_element(const MsCheckProgram *program, MsTy elem) {
  const MsBuiltin b = ms_ty_builtin(&program->types, elem);
  return ms_ty_array(&program->types, elem, NULL, NULL) || ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_Bool;
}

/* An array of Strings or records is a pointer to frame storage (or, as a record field, to a block the record owns), so it may not be a type argument. */
bool ms_check_owned_array(const MsCheckProgram *program, MsTy ty) {
  MsTy elem = MS_TY_NONE;
  return ms_ty_array(&program->types, ty, NULL, &elem) && !plain_element(program, elem) && ms_ty_kind(&program->types, elem) != MS_TY_VARIABLE;
}

static void reject_escaping_array(Resolver *resolver, MsPos pos, MsTy ty, const char *where) {
  if (resolver->report && ms_check_owned_array(resolver->program, ty)) {
    ms_check_reportf(resolver->program, resolver->module, pos, MS_CHECK_TYPE,
                     "%T cannot be %s yet: its storage lives in the frame that made it; pass it as a parameter or use List[T]", ty, where);
  }
}

MsTy resolver_function(Resolver *resolver, MsParams params, const MsTypeRef *result) {
  MsCheckProgram *program = resolver->program;
  if (resolver->report && params.len > MAX_DECLARED_PARAMS) {
    ms_check_reportf(program, resolver->module, params.ptr[MAX_DECLARED_PARAMS]->pos, MS_CODE(3000, 18),
                     "a function takes at most 32 parameters; pass a record instead");
  }
  MsTyParamList list = {0};
  resolver_params(resolver, params, &list);
  const MsTy returns = result != NULL ? resolver_type(resolver, result) : resolver_primitive(program, MS_BUILTIN_Void);
  const MsName fn = ms_names_intern(program->names, ms_span_of_text("fn"));
  const MsTy function = ms_ty_intern(&program->types, &(MsTyDesc){
      .name = fn, .id = fn, .kind = MS_TY_FUNCTION, .params = list.ptr, .param_count = (uint32_t)list.len,
      .result = returns, .result_ref = result != NULL && result->is_ref});
  ms_ty_param_list_free(&list);
  return function;
}

/* Whether `Simd[elem, lanes]` can be one register: a number or Bool lane, a power-of-two lane count of 2 to 64, and at most
 * 512 bits. A lane count or element that is still a type variable passes; the instance is checked again when it is known. */
static bool simd_shape_ok(const MsCheckProgram *program, MsTy elem, MsTy lanes) {
  const MsTyTable *types = &program->types;
  const MsBuiltin b = ms_ty_builtin(types, elem);
  const bool variable = ms_ty_kind(types, elem) == MS_TY_VARIABLE;
  if (!variable && !(ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_Bool)) return false;
  if (ms_ty_kind(types, lanes) != MS_TY_PRIMITIVE) return ms_ty_kind(types, lanes) == MS_TY_VARIABLE;
  const uint32_t n = ms_ty_row(types, lanes)->def;
  if (n < 2 || n > 64 || (n & (n - 1)) != 0) return false;
  const uint32_t bits = b == MS_BUILTIN_Bool || variable ? 8 : (b == MS_BUILTIN_Int8 || b == MS_BUILTIN_UInt8) ? 8 : (b == MS_BUILTIN_Int16 || b == MS_BUILTIN_UInt16) ? 16 : (b == MS_BUILTIN_Int32 || b == MS_BUILTIN_UInt32 || b == MS_BUILTIN_Float32) ? 32 : 64;
  return n * bits <= 512;
}

static MsTy resolver_array(Resolver *resolver, const MsTypeRef *type) {
  MsCheckProgram *program = resolver->program;
  if (type->args.len == 0 && type->array_len == 0) {
    if (resolver->report) ms_check_reportf(program, resolver->module, type->pos, MS_CHECK_TYPE, "%s length must be positive", type->simd ? "Simd" : "fixed-size array");
    return MS_TY_NONE;
  }
  const MsTy elem = resolver_type(resolver, type->result);
  if (elem == MS_TY_NONE || ms_ty_is_invalid(&program->types, elem)) return MS_TY_NONE;
  MsTy inner = MS_TY_NONE;
  if (!type->simd && !resolver->allow_c_array && ms_ty_array(&program->types, elem, NULL, &inner) && !plain_element(program, inner)) {
    if (resolver->report) ms_check_reportf(program, resolver->module, type->pos, MS_CHECK_TYPE, "an array of arrays holds numbers or Bool only; put the inner %T in a record", inner);
    return MS_TY_NONE;
  }
  MsTy size = type->args.len != 0 ? resolver_type(resolver, type->args.ptr[0]) : MS_TY_NONE;
  if (type->args.len == 0) {
    MsStrBuild digits = ms_strbuild_new();
    ms_strbuild_printf(&digits, "%u", type->array_len);
    const MsName number = ms_names_intern(program->names, ms_strbuild_span(&digits));
    ms_strbuild_free(&digits);
    size = ms_ty_intern(&program->types, &(MsTyDesc){.name = number, .id = number, .kind = MS_TY_PRIMITIVE, .def = type->array_len});
  }
  if (size == MS_TY_NONE) return MS_TY_NONE;
  if (type->simd && !simd_shape_ok(program, elem, size)) {
    if (resolver->report) ms_check_reportf(program, resolver->module, type->pos, MS_CHECK_TYPE, "Simd[T, N] holds N lanes of a number or Bool type, with N a power of two from 2 to 64 and at most 512 bits in all");
    return MS_TY_NONE;
  }
  const MsName array = ms_names_intern(program->names, ms_span_of_text(type->simd ? "Simd" : "Array"));
  const MsTy args[2] = {elem, size};
  return ms_ty_intern(&program->types, &(MsTyDesc){.name = array, .id = array, .kind = MS_TY_TYPE, .builtin = type->simd ? MS_BUILTIN_Simd : MS_BUILTIN_Array, .args = args, .arg_count = 2});
}

MsTy resolver_type(Resolver *resolver, const MsTypeRef *type) {
  MsSymbolId alias = 0;
  const MsTy resolved = type->kind == MS_TYPE_FN ? resolver_function(resolver, type->params, type->result)
                        : type->kind == MS_TYPE_ARRAY ? resolver_array(resolver, type) : named_type(resolver, type, &alias);
  const MsTy *args = ms_ty_args(&resolver->program->types, resolved);
  for (uint32_t i = 0; resolved != MS_TY_NONE && !ms_ty_array(&resolver->program->types, resolved, NULL, NULL) && i < ms_ty_arg_count(&resolver->program->types, resolved) && i < type->args.len; i++) {
    reject_escaping_array(resolver, type->args.ptr[i]->pos, args[i], "held by another type");
  }
  if (resolver->module < resolver->program->user_modules) {
    ms_type_ref_record_list_push(&resolver->program->type_refs, (MsTypeRefRecord){
        .module = resolver->module, .node = type->id, .ty = resolved, .offset = type->pos.offset,
        .name = type->kind == MS_TYPE_NAMED ? type->name : type->kind == MS_TYPE_ARRAY ? ms_names_intern(resolver->program->names, ms_span_of_text(type->simd ? "Simd" : "Array")) : MS_NAME_EMPTY,
        .alias = alias});
  }
  return resolved;
}

/* ---- declaration type variables ---- */

bool ms_check_intrinsic_type_param(const MsCheckProgram *program, MsName name) {
  static const char *const RESERVED[] = {"Equal", "Comparable", "Hashable", "Clonable"};
  const MsSpan text = ms_names_span(program->names, name);
  if (ms_builtin_primitive(text) != MS_BUILTIN_NONE) return true;
  for (size_t i = 0; i < MS_COUNT_OF(RESERVED); i++) if (ms_span_is_text(text, RESERVED[i])) return true;
  return false;
}

void ms_check_report_type_param(MsCheckProgram *program, uint32_t module, const MsTypeParam *param) {
  ms_check_reportf(program, module, param->pos, MS_CHECK_RESOLUTION, "duplicate or intrinsic type parameter %N; choose a different type parameter name", param->name);
}

MsTy ms_check_param_variable(MsCheckProgram *program, uint32_t module, const MsTypeParam *param) {
  const MsTy variable = ms_ty_variable_new(&program->types, param->name, ms_check_unique_id(program, "var"));
  MsTyVariable *rec = ms_ty_variable(&program->types, variable);
  rec->module = module;
  rec->offset = param->pos.offset;
  return variable;
}

void ms_check_type_variables(MsCheckProgram *program, uint32_t module) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    MsSymbol *sym = &program->symbols.ptr[id];
    const MsTypeParams params = ms_check_decl_type_params(sym->decl);
    sym->var_at = (uint32_t)program->symbol_vars.len;
    for (uint32_t i = 0; i < params.len; i++) {
      bool rep = false;
      for (uint32_t b = 0; b < i; b++) rep = rep || params.ptr[b]->name == params.ptr[i]->name;
      if (ms_check_is_user_module(program, module) && (rep || ms_check_intrinsic_type_param(program, params.ptr[i]->name))) {
        ms_check_report_type_param(program, module, params.ptr[i]);
      }
      ms_ty_list_push(&program->symbol_vars, ms_check_param_variable(program, module, params.ptr[i]));
    }
    sym->var_count = params.len;
    if (sym->def != 0 && sym->var_count != 0) {
      MsDef *def = ms_defs_get(&program->defs, sym->def);
      for (uint32_t i = 0; i < sym->var_count; i++) ms_ty_list_push(&def->variables, program->symbol_vars.ptr[sym->var_at + i]);
      const MsTyRow row = *ms_ty_row(&program->types, sym->ty);
      sym->ty = ms_ty_intern(&program->types, &(MsTyDesc){.name = row.name, .id = row.id, .kind = (MsTyKind)row.kind, .builtin = (MsBuiltin)row.builtin,
                                                          .def = row.def, .args = program->symbol_vars.ptr + sym->var_at, .arg_count = sym->var_count});
    }
  }
}

/* ---- declaration signatures (from signatures.c) ---- */

static void resolve_bounds(Resolver *resolver, const MsSymbol *symbol) {
  MsCheckProgram *program = resolver->program;
  const MsTypeParams params = ms_check_decl_type_params(symbol->decl);
  if (resolver->report && symbol->kind == MS_SYMBOL_FN && symbol->var_count > MAX_FUNCTION_TYPE_PARAMS && params.len > 0) {
    const uint32_t at = params.len > MAX_FUNCTION_TYPE_PARAMS ? MAX_FUNCTION_TYPE_PARAMS : params.len - 1;
    ms_check_reportf(program, resolver->module, params.ptr[at]->pos, MS_CODE(3000, 18),
                     "a function takes at most 16 type parameters; group related ones into a record type");
  }
  const size_t scope = resolver->names.len - (params.len < symbol->var_count ? params.len : symbol->var_count);
  bool defaulted = false;
  for (uint32_t i = 0; i < params.len && i < symbol->var_count; i++) {
    MsTyVariable *var = ms_ty_variable(&program->types, program->symbol_vars.ptr[symbol->var_at + i]);
    var->bounds.len = 0;
    for (uint32_t b = 0; b < params.ptr[i]->bounds.len; b++) {
      const MsTy resolved = resolver_bound(resolver, params.ptr[i]->bounds.ptr[b]);
      if (resolved != MS_TY_NONE) ms_ty_list_push(&var->bounds, resolved);
    }
    if (params.ptr[i]->def == NULL) {
      if (defaulted && resolver->report) {
        ms_check_reportf(program, resolver->module, params.ptr[i]->pos, MS_CODE(3000, 18),
                         "type parameter %N needs a default because an earlier parameter has one; give %N a default or move it before the defaulted parameters",
                         params.ptr[i]->name, params.ptr[i]->name);
      }
      continue;
    }
    defaulted = true;
    const size_t nlen = resolver->names.len, tlen = resolver->types.len;
    resolver->names.len = scope + i; resolver->types.len = scope + i;
    var->default_ty = resolver_type(resolver, params.ptr[i]->def);
    resolver->names.len = nlen; resolver->types.len = tlen;
    if (resolver->report && var->default_ty != MS_TY_NONE) {
      ms_pending_default_list_push(&program->pending_defaults, (MsPendingDefault){
          .module = resolver->module, .pos = params.ptr[i]->def->pos, .variable = var->default_ty,
          .owner = program->symbol_vars.ptr[symbol->var_at + i]});
    }
  }
}

static bool mentions_self(const MsCheckProgram *program, const MsTypeRef *type) {
  if (type == NULL) return false;
  if (ms_span_is_text(ms_names_span(program->names, type->name), "Self")) return true;
  for (uint32_t at = 0; at < type->args.len; at++) if (mentions_self(program, type->args.ptr[at])) return true;
  for (uint32_t at = 0; at < type->params.len; at++) if (mentions_self(program, type->params.ptr[at]->ty)) return true;
  return mentions_self(program, type->result);
}

static bool self_misplaced(const MsCheckProgram *program, const MsFunc *func) {
  for (uint32_t at = 0; at < func->params.len; at++) {
    const MsTypeRef *t = func->params.ptr[at]->ty;
    const bool whole = t != NULL && t->args.len == 0 && t->params.len == 0 && ms_span_is_text(ms_names_span(program->names, t->name), "Self");
    if (!whole && mentions_self(program, t)) return true;
  }
  const MsTypeRef *r = func->result;
  const bool whole = r != NULL && r->args.len == 0 && r->params.len == 0 && ms_span_is_text(ms_names_span(program->names, r->name), "Self");
  return !whole && mentions_self(program, r);
}

static void resolve_interface(Resolver *resolver, MsDef *def, const MsDecl *decl, MsTy self) {
  resolver->self = self;
  for (uint32_t i = 0; i < decl->u.iface.methods.len; i++) {
    const MsMethod *m = decl->u.iface.methods.ptr[i];
    const size_t mark = resolver->names.len;
    MsTyList own = {0};
    for (uint32_t at = 0; at < m->func.type_params.len; at++) {
      const MsTypeParam *p = m->func.type_params.ptr[at];
      const MsTy var = ms_check_param_variable(resolver->program, resolver->module, p);
      ms_ty_list_push(&own, var); ms_name_list_push(&resolver->names, p->name); ms_ty_list_push(&resolver->types, var);
    }
    for (uint32_t at = 0; at < m->func.type_params.len; at++) {
      const MsTypeParam *p = m->func.type_params.ptr[at];
      MsTyVariable *rec = ms_ty_variable(&resolver->program->types, own.ptr[at]);
      for (uint32_t b = 0; b < p->bounds.len; b++) {
        const MsTy res = resolver_bound(resolver, p->bounds.ptr[b]);
        if (res != MS_TY_NONE) ms_ty_list_push(&rec->bounds, res);
      }
      if (p->def != NULL) rec->default_ty = resolver_type(resolver, p->def);
    }
    const MsTy ty = resolver_function(resolver, m->func.params, m->func.result);
    if (self_misplaced(resolver->program, &m->func)) {
      ms_check_reportf(resolver->program, resolver->module, m->pos, MS_CODE(3000, 18),
                       "Self can only be a whole parameter or result type of an interface operation; write 'other: Self', not 'List[Self]'");
    }
    ms_name_list_truncate(&resolver->names, mark);
    ms_ty_list_truncate(&resolver->types, mark);
    ms_operation_list_push(&def->operations, (MsOperation){.name = m->func.name, .ty = ty, .decl = {resolver->module, m->id}, .variables = own});
  }
  resolver->self = MS_TY_NONE;
}

static void resolve_symbol(Resolver *resolver, MsSymbol *symbol) {
  const MsDecl *decl = symbol->decl;
  const size_t mark = resolver->names.len;
  resolver_enter_symbol(resolver, symbol);
  MsDef *def = symbol->def != 0 ? ms_defs_get(&resolver->program->defs, symbol->def) : NULL;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: symbol->ty = resolver_function(resolver, decl->u.fn.params, decl->u.fn.result); break;
  case MS_D_TYPE: {
    const bool prev_arr = resolver->allow_c_array;
    resolver->allow_c_array = decl->u.type.external;
    resolver->stored = true;
    resolver_params(resolver, decl->u.type.fields, &def->fields);
    resolver->stored = false;
    resolver->allow_c_array = prev_arr;
    break;
  }
  case MS_D_ENUM:
    for (uint32_t i = 0; i < decl->u.enumeration.cases.len; i++) {
      MsTyCase c = {.name = decl->u.enumeration.cases.ptr[i]->name};
      resolver->stored = true;
      resolver_params(resolver, decl->u.enumeration.cases.ptr[i]->fields, &c.fields);
      resolver->stored = false;
      ms_ty_case_list_push(&def->cases, c);
    }
    break;
  case MS_D_INTERFACE: resolve_interface(resolver, def, decl, symbol->ty); break;
  case MS_D_ALIAS: case MS_D_CONST: case MS_D_IMPL: case MS_D_TEST: break;
  }
  ms_name_list_truncate(&resolver->names, mark);
  ms_ty_list_truncate(&resolver->types, mark);
}

static void resolve_all_bounds(Resolver *resolver, uint32_t module) {
  MsCheckProgram *program = resolver->program;
  const MsSymbolId from = program->modules.ptr[module].symbols_from, to = program->modules.ptr[module].symbols_to;
  for (MsSymbolId id = from; id < to; id++) {
    if (program->symbols.ptr[id].module != module) continue;
    const size_t mark = resolver->names.len;
    resolver_enter_symbol(resolver, &program->symbols.ptr[id]);
    resolve_bounds(resolver, &program->symbols.ptr[id]);
    ms_name_list_truncate(&resolver->names, mark);
    ms_ty_list_truncate(&resolver->types, mark);
  }
}

void ms_check_aliases(MsCheckProgram *program, uint32_t module) {
  Resolver resolver;
  resolver_init(&resolver, program, module);
  const MsSymbolId from = program->modules.ptr[module].symbols_from, to = program->modules.ptr[module].symbols_to;
  for (MsSymbolId id = from; id < to; id++) {
    if (program->symbols.ptr[id].module == module && program->symbols.ptr[id].decl->kind == MS_D_ALIAS) resolve_alias(&resolver, &program->symbols.ptr[id]);
  }
  resolver_free(&resolver);
}

void ms_check_signatures(MsCheckProgram *program, uint32_t module) {
  Resolver resolver;
  resolver_init(&resolver, program, module);
  const MsSymbolId from = program->modules.ptr[module].symbols_from, to = program->modules.ptr[module].symbols_to;
  const bool reporting = resolver.report;
  const size_t pending_defaults = program->pending_defaults.len, pending_bounds = program->pending_bounds.len;
  resolver.report = false;
  for (size_t round = 0; round < 8; round++) {
    uint64_t before = 0, after = 0;
    for (MsSymbolId id = from; id < to; id++) {
      const MsSymbol *s = &program->symbols.ptr[id];
      for (uint32_t at = 0; s->module == module && at < s->var_count; at++) before = before * 31 + ms_ty_variable(&program->types, program->symbol_vars.ptr[s->var_at + at])->default_ty;
    }
    resolve_all_bounds(&resolver, module);
    for (MsSymbolId id = from; id < to; id++) {
      const MsSymbol *s = &program->symbols.ptr[id];
      for (uint32_t at = 0; s->module == module && at < s->var_count; at++) after = after * 31 + ms_ty_variable(&program->types, program->symbol_vars.ptr[s->var_at + at])->default_ty;
    }
    if (before == after) break;
  }
  resolver.report = reporting;
  program->pending_defaults.len = pending_defaults;
  program->pending_bounds.len = pending_bounds;
  resolve_all_bounds(&resolver, module);
  for (MsSymbolId id = from; id < to; id++) if (program->symbols.ptr[id].module == module) resolve_symbol(&resolver, &program->symbols.ptr[id]);
  program->properties.shared_stamp = 0; /* the shared interfaces of this module have their bounds now */
  resolver_free(&resolver);
}

/* ---- finite generic applications of declarations and functions ---- */

typedef struct FinEdge { MsSymbolId owner, target; const MsTy *args; size_t arg_count; bool plain; MsPos pos; MsName part[2]; } FinEdge;
MS_LIST_DEFINE(FinEdgeList, fin_edge_list, FinEdge)
typedef struct FinNode { bool present, recursive; FinEdgeList edges; const MsTy *variables, *active; size_t variable_count, active_count; } FinNode;
typedef struct FinPass { MsCheckProgram *program; FinNode *nodes; MsTyList visited; FinEdgeList reported; } FinPass;

static void collect_fin(FinPass *pass, MsSymbolId owner, MsTy ty, MsPos pos, MsName first, MsName second) {
  const MsCheckProgram *program = pass->program;
  const MsTyTable *types = &program->types;
  if (ty == MS_TY_NONE) return;
  const MsTyKind kind = ms_ty_kind(types, ty);
  const uint32_t def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE || kind == MS_TY_CONTRACT ? ms_ty_row(types, ty)->def : 0;
  if (def != 0) {
    const MsSymbolId target = ms_defs_get(&program->defs, def)->symbol;
    if (target != 0 && pass->nodes[target].present) {
      const size_t count = ms_ty_arg_count(types, ty);
      MsTy *copy = MS_ARENA_NEW_ARRAY(&pass->program->arena, MsTy, count + 1);
      for (size_t at = 0; at < count; at++) copy[at] = ms_ty_args(types, ty)[at];
      fin_edge_list_push(&pass->nodes[owner].edges, (FinEdge){.owner = owner, .target = target, .args = copy, .arg_count = count, .pos = pos, .part = {first, second}});
    }
  }
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) collect_fin(pass, owner, ms_ty_args(types, ty)[i], pos, first, second);
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) collect_fin(pass, owner, ms_ty_params(types, ty)[i].ty, pos, first, second);
  collect_fin(pass, owner, ms_ty_result(types, ty), pos, first, second);
}

static bool same_arguments(const MsTy *l, size_t lc, const MsTy *r, size_t rc) {
  if (lc != rc) return false;
  for (size_t i = 0; i < lc; i++) if (l[i] != r[i]) return false;
  return true;
}

static void report_edge(FinPass *pass, const FinEdge *edge) {
  const MsCheckProgram *program = pass->program;
  for (size_t i = 0; i < pass->reported.len; i++) {
    if (pass->reported.ptr[i].pos.offset == edge->pos.offset &&
        program->symbols.ptr[pass->reported.ptr[i].owner].module == program->symbols.ptr[edge->owner].module) return;
  }
  fin_edge_list_push(&pass->reported, *edge);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "recursive generic applications must preserve their parameters");
  if (edge->plain) {
    ms_strbuild_append_text(&text, "; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])");
  } else {
    ms_check_appendf(program, &text, " in %N", program->symbols.ptr[edge->owner].name);
    for (size_t i = 0; i < 2; i++) if (edge->part[i] != MS_NAME_EMPTY) ms_check_appendf(program, &text, ".%N", edge->part[i]);
    ms_strbuild_append_text(&text, "; keep the same type arguments in the same positions along a recursive cycle");
  }
  ms_check_report(pass->program, program->symbols.ptr[edge->owner].module, edge->pos, MS_CODE(3040, 0), ms_strbuild_finish(&text));
}

static void visit_fin(FinPass *pass, MsSymbolId id, const MsTy *args, size_t count) {
  MsCheckProgram *program = pass->program;
  const MsTy app = resolver_apply(program, program->symbols.ptr[id].ty, args, count);
  for (size_t i = 0; i < pass->visited.len; i++) if (pass->visited.ptr[i] == app) return;
  ms_ty_list_push(&pass->visited, app);
  FinNode *node = &pass->nodes[id];
  node->active = args; node->active_count = count;
  for (size_t i = 0; i < node->edges.len; i++) {
    const FinEdge *edge = &node->edges.ptr[i];
    if (!pass->nodes[edge->target].recursive) continue;
    const size_t wanted = edge->arg_count;
    MsTy *next = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, wanted + 1);
    for (size_t at = 0; at < wanted; at++) {
      next[at] = ms_ty_subst(&program->types, edge->args[at], node->variables, args, count < node->variable_count ? count : node->variable_count);
    }
    const FinNode *target = &pass->nodes[edge->target];
    if (target->active != NULL) { if (!same_arguments(target->active, target->active_count, next, wanted)) report_edge(pass, edge); continue; }
    visit_fin(pass, edge->target, next, wanted);
  }
  node->active = NULL;
}

static void finish_fin(FinPass *pass) {
  MsCheckProgram *program = pass->program;
  const size_t count = program->symbols.len;
  for (size_t id = 1; id < count; id++) pass->nodes[id].recursive = pass->nodes[id].present;
  for (bool changed = true; changed;) {
    changed = false;
    for (size_t id = 1; id < count; id++) {
      size_t live = 0;
      for (size_t at = 0; pass->nodes[id].recursive && at < pass->nodes[id].edges.len; at++) {
        live += pass->nodes[pass->nodes[id].edges.ptr[at].target].recursive ? 1 : 0;
      }
      if (pass->nodes[id].recursive && live == 0) { pass->nodes[id].recursive = false; changed = true; }
    }
  }
  for (MsSymbolId id = 1; id < count; id++) if (pass->nodes[id].recursive) visit_fin(pass, id, pass->nodes[id].variables, pass->nodes[id].variable_count);
  for (MsSymbolId id = 1; id < count; id++) fin_edge_list_free(&pass->nodes[id].edges);
  ms_ty_list_free(&pass->visited);
  fin_edge_list_free(&pass->reported);
}

void ms_check_finite_types(MsCheckProgram *program) {
  FinPass pass = {.program = program, .nodes = MS_ARENA_NEW_ARRAY(&program->arena, FinNode, program->symbols.len + 1)};
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    const MsSymbol *s = &program->symbols.ptr[id];
    const bool present = ms_check_is_user_module(program, s->module) && s->kind == MS_SYMBOL_TYPE && s->def != 0 && s->decl != NULL &&
                         (s->decl->kind == MS_D_TYPE || s->decl->kind == MS_D_ENUM || s->decl->kind == MS_D_INTERFACE);
    pass.nodes[id] = (FinNode){.present = present};
    if (present) {
      const MsDef *def = ms_defs_get(&program->defs, s->def);
      pass.nodes[id].variables = def->variables.ptr; pass.nodes[id].variable_count = def->variables.len;
    }
  }
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    if (!pass.nodes[id].present) continue;
    const MsSymbol *s = &program->symbols.ptr[id];
    const MsDef *def = ms_defs_get(&program->defs, s->def);
    const MsDecl *d = s->decl;
    for (size_t i = 0; d->kind == MS_D_TYPE && i < def->fields.len && i < d->u.type.fields.len; i++) {
      collect_fin(&pass, id, def->fields.ptr[i].ty, d->u.type.fields.ptr[i]->pos, def->fields.ptr[i].name, MS_NAME_EMPTY);
    }
    for (size_t i = 0; d->kind == MS_D_ENUM && i < def->cases.len && i < d->u.enumeration.cases.len; i++) {
      const MsTyCase *row = &def->cases.ptr[i];
      const MsCase *wr = d->u.enumeration.cases.ptr[i];
      for (size_t at = 0; at < row->fields.len && at < wr->fields.len; at++) collect_fin(&pass, id, row->fields.ptr[at].ty, wr->fields.ptr[at]->pos, row->name, row->fields.ptr[at].name);
    }
    for (size_t i = 0; d->kind == MS_D_INTERFACE && i < def->operations.len && i < d->u.iface.methods.len; i++) {
      collect_fin(&pass, id, def->operations.ptr[i].ty, d->u.iface.methods.ptr[i]->pos, def->operations.ptr[i].name, MS_NAME_EMPTY);
    }
  }
  finish_fin(&pass);
}

typedef struct FinScan { FinPass *pass; MsSymbolId owner; const MsFacts *facts; MsNode callee; } FinScan;

static void push_fin_edge(FinScan *scan, const MsRef *ref, const MsTy *args, size_t count, MsPos pos) {
  const MsSymbolId target = ms_check_decl_symbol(scan->pass->program, ref->decl.module, ref->decl.node);
  if (target == 0 || !scan->pass->nodes[target].present) return;
  MsTy *copy = MS_ARENA_NEW_ARRAY(&scan->pass->program->arena, MsTy, count + 1);
  for (size_t i = 0; i < count; i++) copy[i] = args[i];
  fin_edge_list_push(&scan->pass->nodes[scan->owner].edges,
                     (FinEdge){.owner = scan->owner, .target = target, .args = copy, .arg_count = count, .plain = true, .pos = pos});
}

static void on_fin_scan_expr(void *ctx, const MsExpr *expr) {
  FinScan *scan = ctx;
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(scan->facts, expr->id);
    scan->callee = expr->u.call.callee->id;
    if (call != NULL && call->type_arg_count != 0 && (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_TYPE)) {
      push_fin_edge(scan, &call->callee, call->type_args, call->type_arg_count, expr->pos);
    }
  } else if (expr->kind == MS_E_APPLY && expr->u.apply.types.len != 0 && expr->id != scan->callee) {
    const MsRef *ref = ms_facts_ref(scan->facts, expr->id);
    const MsTy shown = ms_facts_type(scan->facts, expr->id);
    if (ref == NULL || ref->kind != MS_REF_FUNCTION || shown == MS_TY_NONE) return;
    const MsSymbolId target = ms_check_decl_symbol(scan->pass->program, ref->decl.module, ref->decl.node);
    if (target == 0 || !scan->pass->nodes[target].present) return;
    const FinNode *node = &scan->pass->nodes[target];
    MsTy *bound = MS_ARENA_NEW_ARRAY(&scan->pass->program->arena, MsTy, node->variable_count + 1);
    if (ms_check_unify(&scan->pass->program->types, scan->pass->program->symbols.ptr[target].ty, shown, node->variables, node->variable_count, bound)) {
      push_fin_edge(scan, ref, bound, node->variable_count, expr->pos);
    }
  }
}

void ms_check_finite_functions(MsCheckProgram *program) {
  FinPass pass = {.program = program, .nodes = MS_ARENA_NEW_ARRAY(&program->arena, FinNode, program->symbols.len + 1)};
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    const MsSymbol *s = &program->symbols.ptr[id];
    const bool present = ms_check_is_user_module(program, s->module) && s->decl != NULL && s->var_count != 0 &&
                         ((s->kind == MS_SYMBOL_FN && s->decl->kind == MS_D_FN) || (s->kind == MS_SYMBOL_TYPE && s->decl->kind == MS_D_TYPE));
    pass.nodes[id] = (FinNode){.present = present, .variables = program->symbol_vars.ptr + s->var_at, .variable_count = s->var_count};
  }
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    if (!pass.nodes[id].present) continue;
    FinScan scan = {.pass = &pass, .owner = id, .facts = &program->modules.ptr[program->symbols.ptr[id].module].facts};
    ms_walk_decl(&(MsVisitor){.ctx = &scan, .expr = on_fin_scan_expr}, program->symbols.ptr[id].decl);
  }
  finish_fin(&pass);
}
