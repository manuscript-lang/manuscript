/* compiler/check/declare.c: program setup, diagnostics formatting, declaration pass, exports, and constants. */
#include "abi/prelude.h"
#include "base/alloc.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/program.h"
#include "compiler/check/types.h"

/* ---- program lifecycle & symbol indexing ---- */

void ms_check_program_init(MsCheckProgram *program, MsNames *names) {
  *program = (MsCheckProgram){.arena = ms_arena_new(), .names = names};
  ms_tys_init(&program->types);
  ms_defs_init(&program->defs);
  ms_symbol_list_push(&program->symbols, (MsSymbol){0});
}

static void index_decl_symbols(MsCheckProgram *program, size_t from) {
  for (size_t id = from; id < program->symbols.len; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (sym->decl == NULL || sym->module >= program->decl_modules_len) continue;
    const uint32_t base = program->decl_base[sym->module];
    if (sym->decl->id < program->decl_base[sym->module + 1] - base && program->decl_symbols[base + sym->decl->id] == 0) {
      program->decl_symbols[base + sym->decl->id] = (MsSymbolId)id;
    }
  }
  program->decl_symbols_len = program->symbols.len;
}

static void build_decl_symbols(MsCheckProgram *program) {
  const size_t nmod = program->modules.len;
  ms_free(program->decl_symbols);
  ms_free(program->decl_base);
  program->decl_base = ms_alloc((nmod + 1) * sizeof *program->decl_base);
  uint32_t total = 0;
  for (size_t m = 0; m < nmod; m++) {
    program->decl_base[m] = total;
    const MsModule *tree = program->modules.ptr[m].tree;
    total += tree != NULL ? tree->node_count : 0;
  }
  program->decl_base[nmod] = total;
  program->decl_symbols = ms_alloc_zeroed(((size_t)total + 1) * sizeof *program->decl_symbols);
  program->decl_modules_len = nmod;
  index_decl_symbols(program, 1);
}

MsSymbolId ms_check_decl_symbol(MsCheckProgram *program, uint32_t module, uint32_t node) {
  if (program->decl_base == NULL || program->decl_modules_len != program->modules.len) build_decl_symbols(program);
  else if (program->decl_symbols_len != program->symbols.len) index_decl_symbols(program, program->decl_symbols_len);
  if (module >= program->decl_modules_len || node >= program->decl_base[module + 1] - program->decl_base[module]) return 0;
  return program->decl_symbols[program->decl_base[module] + node];
}

static void free_facts(MsFacts *facts) {
  ms_call_list_free(&facts->calls);
  ms_free(facts->call_at);
  ms_free(facts->conversion_bits);
  ms_conversion_list_free(&facts->conversions);
  ms_closer_list_free(&facts->closers);
}

MsNameIndex ms_name_index_take(MsCheckProgram *program) {
  const MsNameIndex index = program->spare_names;
  program->spare_names = (MsNameIndex){0};
  return index;
}

void ms_name_index_give(MsCheckProgram *program, MsNameIndex *index) {
  if (program->spare_names.at == NULL) program->spare_names = *index;
  else ms_free(index->at);
  *index = (MsNameIndex){0};
}

uint32_t *ms_name_index_slot(MsNameIndex *index, MsName name) {
  if (name >= index->len) {
    size_t grown = index->len == 0 ? 64 : index->len;
    while (grown <= name) grown *= 2;
    index->at = ms_realloc(index->at, grown * sizeof *index->at);
    __builtin_memset(index->at + index->len, 0, (grown - index->len) * sizeof *index->at);
    index->len = grown;
  }
  return &index->at[name];
}

void ms_check_program_free(MsCheckProgram *program) {
  ms_free(program->spare_names.at);
  ms_free(program->case_names.at);
  for (size_t i = 0; i < program->modules.len; i++) {
    ms_scope_free(&program->modules.ptr[i].scope);
    ms_scope_free(&program->modules.ptr[i].imports);
    ms_scope_free(&program->modules.ptr[i].namespaces);
    free_facts(&program->modules.ptr[i].facts);
    free_facts(&program->modules.ptr[i].constant_scratch);
  }
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    ms_string_release(&program->diagnostics.ptr[i].message);
    ms_string_release(&program->diagnostics.ptr[i].fix_text);
  }
  for (size_t i = 0; i < program->ownership.len; i++) {
    ms_string_release(&program->ownership.ptr[i].message);
    ms_string_release(&program->ownership.ptr[i].fix_text);
  }
  ms_module_list_free(&program->modules);
  ms_symbol_list_free(&program->symbols);
  ms_ty_list_free(&program->symbol_vars);
  ms_check_diag_list_free(&program->diagnostics);
  ms_local_record_list_free(&program->bindings);
  ms_type_ref_record_list_free(&program->type_refs);
  ms_pending_bound_list_free(&program->pending_bounds);
  ms_check_diag_list_free(&program->deferred);
  ms_check_diag_list_free(&program->ownership);
  ms_pending_default_list_free(&program->pending_defaults);
  ms_check_lazy_std_free(program);
  ms_methods_free(&program->methods);
  ms_method_key_list_free(&program->method_index.by_name);
  ms_method_key_list_free(&program->method_index.by_head);
  for (size_t m = 0; m < program->method_index.decl_modules; m++) ms_free(program->method_index.by_decl[m]);
  ms_free(program->method_index.by_decl);
  ms_property_memo_free(&program->properties);
  ms_free(program->decl_symbols);
  ms_free(program->decl_base);
  ms_scope_free(&program->prelude_types);
  ms_scope_free(&program->prelude_values);
  ms_defs_free(&program->defs);
  ms_tys_free(&program->types);
  ms_arena_free(&program->arena);
}

uint32_t ms_check_add_module(MsCheckProgram *program, MsName file, const MsModule *tree) {
  ms_module_list_push(&program->modules, (MsModuleInfo){.file = file, .id = file, .tree = tree});
  return (uint32_t)program->modules.len - 1;
}

/* ---- diagnostic reporting & formatting ---- */

void ms_check_report(MsCheckProgram *program, uint32_t module, MsPos pos, MsCheckPhase phase, MsString message) {
  ms_check_diag_list_push(&program->diagnostics, (MsCheckDiag){.module = module, .pos = pos, .phase = phase, .message = message, .stage = program->stage});
}

void ms_check_appendf_va(const MsCheckProgram *program, MsStrBuild *out, MsCheckFmtExt ext, const char *fmt, va_list *ap) {
  for (const char *p = fmt; *p != '\0'; p++) {
    if (*p != '%') { ms_strbuild_append_byte(out, (uint8_t)*p); continue; }
    if (*++p == '\0') break;
    if (ext != NULL && ext(out, program, *p, ap)) continue;
    switch (*p) {
    case '%': ms_strbuild_append_byte(out, '%'); break;
    case 's': { const char *t = va_arg(*ap, const char *); if (t != NULL) ms_strbuild_append_text(out, t); break; }
    case 'S': ms_strbuild_append(out, *va_arg(*ap, const MsSpan *)); break;
    case 'N': ms_strbuild_append(out, ms_names_span(program->names, va_arg(*ap, MsName))); break;
    case 'T': ms_ty_show(out, program->names, &program->types, va_arg(*ap, MsTy)); break;
    case 'u': ms_strbuild_append_u64(out, va_arg(*ap, unsigned)); break;
    case 'd': ms_strbuild_append_i64(out, va_arg(*ap, int)); break;
    case 'z': if (p[1] == 'u') { p++; ms_strbuild_append_u64(out, (uint64_t)va_arg(*ap, size_t)); } break;
    case 'l': if (p[1] == 'l' && p[2] == 'u') { p += 2; ms_strbuild_append_u64(out, va_arg(*ap, uint64_t)); } break;
    default: ms_strbuild_append_byte(out, '%'); ms_strbuild_append_byte(out, (uint8_t)*p); break;
    }
  }
}

void ms_check_appendf_(const MsCheckProgram *program, MsStrBuild *out, const char *fmt, ...) {
  va_list ap; va_start(ap, fmt); ms_check_appendf_va(program, out, NULL, fmt, &ap); va_end(ap);
}

void ms_check_reportf_(MsCheckProgram *program, uint32_t module, MsPos pos, MsCheckPhase phase, const char *fmt, ...) {
  MsStrBuild text = ms_strbuild_new();
  va_list ap; va_start(ap, fmt); ms_check_appendf_va(program, &text, NULL, fmt, &ap); va_end(ap);
  ms_check_report(program, module, pos, phase, ms_strbuild_finish(&text));
}

void ms_check_defer(MsCheckProgram *program, size_t from) {
  for (size_t i = from; i < program->diagnostics.len; i++) ms_check_diag_list_push(&program->deferred, program->diagnostics.ptr[i]);
  program->diagnostics.len = from;
}

bool ms_check_release(MsCheckProgram *program, uint32_t module, uint32_t offset, MsSpan prefix) {
  for (size_t i = 0; i < program->deferred.len; i++) {
    MsCheckDiag *d = &program->deferred.ptr[i];
    if (d->module != module || d->pos.offset != offset || !ms_span_starts_with(ms_string_span(&d->message), prefix)) continue;
    MsCheckDiag rel = *d;
    rel.stage = MS_STAGE_WALK;
    ms_check_diag_list_push(&program->diagnostics, rel);
    *d = program->deferred.ptr[--program->deferred.len];
    return true;
  }
  return false;
}

void ms_check_release_rest(MsCheckProgram *program) {
  for (size_t i = 0; i < program->deferred.len; i++) ms_check_diag_list_push(&program->diagnostics, program->deferred.ptr[i]);
  program->deferred.len = 0;
}

void ms_check_attach_end(MsCheckProgram *program, MsPos end) {
  MsCheckDiag *last = ms_check_diag_list_last(&program->diagnostics);
  last->has_end = true; last->end = end;
}

void ms_check_attach_fix(MsCheckProgram *program, MsPos pos, MsPos end, MsString replacement) {
  MsCheckDiag *last = ms_check_diag_list_last(&program->diagnostics);
  last->has_fix = true; last->fix_pos = pos; last->fix_end = end; last->fix_text = replacement;
}

/* ---- declaration pass ---- */

MsTypeParams ms_check_decl_type_params(const MsDecl *decl) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN: return decl->u.fn.type_params;
  case MS_D_TYPE: return decl->u.type.type_params;
  case MS_D_ENUM: return decl->u.enumeration.type_params;
  case MS_D_ALIAS: return decl->u.alias.type_params;
  case MS_D_INTERFACE: return decl->u.iface.type_params;
  case MS_D_CONST: case MS_D_IMPL: case MS_D_TEST: break;
  }
  return (MsTypeParams){0};
}

static bool is_type_like(const MsDecl *decl, bool c_struct, MsTyKind *kind) {
  switch ((MsDeclKind)decl->kind) {
  case MS_D_TYPE: *kind = decl->u.type.external && !c_struct ? MS_TY_NATIVE : MS_TY_TYPE; return true;
  case MS_D_ENUM: *kind = MS_TY_ALTERNATIVE; return true;
  case MS_D_INTERFACE: *kind = MS_TY_CONTRACT; return true;
  case MS_D_FN: case MS_D_CONST: case MS_D_ALIAS: case MS_D_IMPL: case MS_D_TEST: return false;
  }
  return false;
}

static MsSymbolKind symbol_kind(const MsDecl *decl) {
  MsTyKind unused = MS_TY_TYPE;
  return is_type_like(decl, false, &unused) ? MS_SYMBOL_TYPE : (decl->kind == MS_D_ALIAS ? MS_SYMBOL_ALIAS : MS_SYMBOL_FN);
}

MsName ms_check_unique_id(MsCheckProgram *program, const char *prefix) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, prefix);
  ms_strbuild_append_u64(&text, ++program->serial);
  const MsName id = ms_names_intern(program->names, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return id;
}

static MsBuiltin builtin_of(const MsCheckProgram *program, const MsSymbol *symbol) {
  const MsSpan file = ms_names_span(program->names, program->modules.ptr[symbol->module].id);
  if (!ms_span_starts_with_text(file, "@std/")) return MS_BUILTIN_NONE;
  const MsBuiltin src = ms_builtin_source(file, ms_names_span(program->names, symbol->name));
  if (src != MS_BUILTIN_NONE) return src;
  MsStrBuild id = ms_strbuild_new();
  ms_std_path(&id, ms_names_span(program->names, symbol->name));
  const MsBuiltin by_id = ms_builtin_from_id(ms_strbuild_span(&id));
  ms_strbuild_free(&id);
  return by_id;
}

static bool prelude_case_name(MsSpan text) {
  return ms_span_is_text(text, "some") || ms_span_is_text(text, "null") || ms_span_is_text(text, "ok") || ms_span_is_text(text, "error");
}

/* The type a built-in declaration stands for: the primitive itself, or a bare row of the checker-built type of that name. */
static MsTy declared_builtin(MsCheckProgram *program, MsName name, MsBuiltin primitive) {
  if (primitive != MS_BUILTIN_NONE) return resolver_primitive(program, primitive);
  const MsBuiltin marker = ms_builtin_marker(ms_names_span(program->names, name));
  return marker == MS_BUILTIN_NONE ? MS_TY_NONE : ms_ty_intern(&program->types, &(MsTyDesc){.name = name, .id = name, .kind = MS_TY_TYPE, .builtin = marker});
}

static bool is_intrinsics_module(const MsCheckProgram *program, uint32_t module) {
  return ms_span_is_text(ms_names_span(program->names, program->modules.ptr[module].id), "@std/intrinsics.ms");
}

void ms_check_declare(MsCheckProgram *program, uint32_t module) {
  const MsModule *tree = program->modules.ptr[module].tree;
  program->modules.ptr[module].symbols_from = (uint32_t)program->symbols.len;
  const bool user = ms_check_is_user_module(program, module);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    const MsDecl *decl = tree->decls[i];
    MsName name = MS_NAME_EMPTY;
    if (!ms_decl_name(decl, &name)) continue;
    const MsSpan text = ms_names_span(program->names, name);
    if (user && prelude_case_name(text)) {
      ms_check_reportf(program, module, decl->pos, MS_CHECK_RESOLUTION,
                       "declaration %N reuses a prelude constructor name; rename it, because %N always refers to the prelude case", name, name);
    }
    if (user && (ms_is_prelude_type(text) || ms_span_is_text(text, "print") || ms_span_is_text(text, "ok_or"))) {
      ms_check_reportf(program, module, decl->pos, MS_CODE(2001, 5),
                       "declaration %N reuses a prelude name; rename it, because %N always refers to the standard declaration", name, name);
      continue;
    }
    for (uint32_t at = 0; user && decl->kind == MS_D_ENUM && at < decl->u.enumeration.cases.len; at++) {
      const MsCase *kase = decl->u.enumeration.cases.ptr[at];
      if (!prelude_case_name(ms_names_span(program->names, kase->name))) continue;
      ms_check_reportf(program, module, kase->pos, MS_CHECK_RESOLUTION,
                       "enum case %N reuses a prelude constructor name; rename it, because %N always refers to the prelude case", kase->name, kase->name);
    }
    const MsBuiltin primitive = ms_builtin_primitive(text);
    if (!user && decl->kind == MS_D_TYPE && decl->u.type.external && is_intrinsics_module(program, module)) {
      /* intrinsics.ms declares each built-in type (a primitive, or `Array`) once, for its documentation and for editors to
       * jump to. The name still resolves to the built-in type, never to a type of its own. */
      MsSymbol sym = {.name = name, .id = ms_check_unique_id(program, "symbol"), .kind = MS_SYMBOL_TYPE, .native = MS_NATIVE_SOURCE,
                      .module = module, .exported = false, .decl = decl, .ty = declared_builtin(program, name, primitive)};
      ms_symbol_list_push(&program->symbols, sym);
      ms_scope_put(&program->modules.ptr[module].scope, name, (MsSymbolId)program->symbols.len - 1);
      continue;
    }
    if (primitive != MS_BUILTIN_NONE || ms_scope_has(&program->modules.ptr[module].scope, name)) {
      ms_check_reportf(program, module, decl->pos, MS_CHECK_RESOLUTION,
                       "duplicate or intrinsic name %N; this name is already declared, imported, or built in, so rename one of them", name);
      continue;
    }
    if (user && decl->kind == MS_D_TYPE && decl->u.type.external && decl->u.type.type_params.len != 0) {
      ms_check_reportf(program, module, decl->pos, MS_CHECK_TYPE,
                       "extern type %N cannot be generic; declare one extern type per native handle", name);
    }
    MsSymbol sym = {.name = name, .id = ms_check_unique_id(program, "symbol"), .kind = symbol_kind(decl),
                    .native = decl->kind == MS_D_FN && decl->u.fn.external ? MS_NATIVE_EXTERN : MS_NATIVE_SOURCE,
                    .module = module, .exported = decl->is_exported, .decl = decl};
    MsTyKind kind = MS_TY_TYPE;
    if (is_type_like(decl, ms_check_decl_is_c_struct(decl), &kind)) {
      sym.def = ms_defs_add(&program->defs, kind, (uint32_t)program->symbols.len);
      sym.ty = ms_ty_intern(&program->types, &(MsTyDesc){.name = sym.name, .id = sym.id, .kind = kind,
                                                         .builtin = builtin_of(program, &sym), .def = sym.def});
    }
    ms_symbol_list_push(&program->symbols, sym);
    ms_scope_put(&program->modules.ptr[module].scope, name, (MsSymbolId)program->symbols.len - 1);
  }
  program->modules.ptr[module].symbols_to = (uint32_t)program->symbols.len;
}

static bool symbol_is_constant(const MsSymbol *sym) { return sym->decl != NULL && sym->decl->kind == MS_D_CONST; }

const char *ms_symbol_description(uint32_t module, const MsSymbol *sym) {
  const bool imp = sym->module != module;
  if (symbol_is_constant(sym)) return imp ? "imported constant" : "constant";
  if (sym->kind == MS_SYMBOL_FN) return imp ? "imported function" : "function";
  if (sym->kind == MS_SYMBOL_TYPE) return imp ? "imported type" : "type";
  return "declaration";
}

/* ---- export visibility ---- */

MS_LIST_DEFINE(SeenTyList, seen_ty_list, MsTy)
typedef struct Walk { MsCheckProgram *program; uint32_t module; MsPos pos; SeenTyList seen; } Walk;

static void exposes(Walk *walk, MsTy ty) {
  const MsTyTable *types = &walk->program->types;
  if (ty == MS_TY_NONE) return;
  for (size_t i = 0; i < walk->seen.len; i++) if (walk->seen.ptr[i] == ty) return;
  seen_ty_list_push(&walk->seen, ty);
  const MsTyKind kind = ms_ty_kind(types, ty);
  const uint32_t def_index = ms_ty_row(types, ty)->def;
  if (def_index != 0 && (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE || kind == MS_TY_CONTRACT)) {
    const MsSymbol *sym = &walk->program->symbols.ptr[ms_defs_get(&walk->program->defs, def_index)->symbol];
    if (sym->module == walk->module && !sym->exported) {
      ms_check_reportf(walk->program, walk->module, walk->pos, MS_CHECK_TYPE,
                       "public signature exposes private type %N; add 'export' to its declaration or keep the function private", sym->name);
    }
  }
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) exposes(walk, ms_ty_args(types, ty)[i]);
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) exposes(walk, ms_ty_params(types, ty)[i].ty);
  if (ms_ty_kind(types, ty) == MS_TY_FUNCTION) exposes(walk, ms_ty_result(types, ty));
}

static void check_export_site(MsCheckProgram *program, uint32_t module, MsPos pos, MsTy ty) {
  Walk walk = {.program = program, .module = module, .pos = pos};
  exposes(&walk, ty);
  seen_ty_list_free(&walk.seen);
}

static void check_export_fields(MsCheckProgram *program, uint32_t module, MsPos pos, const MsTyParamList *list) {
  for (size_t i = 0; i < list->len; i++) check_export_site(program, module, pos, list->ptr[i].ty);
}

void ms_check_exports(MsCheckProgram *program, uint32_t module) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsSymbol *sym = &program->symbols.ptr[id];
    if (!sym->exported || sym->decl == NULL || sym->ty == MS_TY_NONE) continue;
    const MsPos pos = sym->decl->pos;
    if (sym->decl->kind == MS_D_FN || sym->decl->kind == MS_D_ALIAS || sym->decl->kind == MS_D_CONST) {
      check_export_site(program, module, pos, sym->ty);
    } else if (sym->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      check_export_fields(program, module, pos, &def->fields);
      for (size_t i = 0; i < def->cases.len; i++) check_export_fields(program, module, pos, &def->cases.ptr[i].fields);
      for (size_t i = 0; i < def->operations.len; i++) check_export_site(program, module, pos, def->operations.ptr[i].ty);
    }
  }
}

/* ---- module-level constants ---- */

typedef struct Constants { MsCheckProgram *program; uint32_t module; uint8_t *state; bool *reported; } Constants;

static const MsSymbol *find_const_symbol(const Constants *pass, MsName name) {
  const MsModuleInfo *mod = &pass->program->modules.ptr[pass->module];
  const MsSymbolId *id = ms_scope_get(&mod->scope, name);
  if (id == NULL) id = ms_scope_get(&mod->imports, name);
  return id == NULL || *id == 0 ? NULL : &pass->program->symbols.ptr[*id];
}

static void reject_const(Constants *pass, MsPos pos) {
  ms_check_reportf(pass->program, pass->module, pos, MS_CODE(3070, 0),
                   "a constant takes literals, operators, collections, and other constants; compute this value in a function");
}

static bool acceptable(Constants *pass, const MsExpr *expr) {
  switch ((MsExprKind)expr->kind) {
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: return true;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL && !acceptable(pass, expr->u.text.ptr[i].expr)) return false;
    }
    return true;
  case MS_E_LIST:
    for (uint32_t i = 0; i < expr->u.list.len; i++) if (!acceptable(pass, expr->u.list.ptr[i])) return false;
    return true;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) {
      if (!acceptable(pass, expr->u.map.ptr[i].key) || !acceptable(pass, expr->u.map.ptr[i].value)) return false;
    }
    return true;
  case MS_E_UNARY: return acceptable(pass, expr->u.bin.left);
  case MS_E_BINARY: return acceptable(pass, expr->u.bin.left) && acceptable(pass, expr->u.bin.right);
  case MS_E_MEMBER: {
    const MsExpr *left = expr->u.member.left;
    const MsSymbol *sym = left->kind == MS_E_NAME ? find_const_symbol(pass, left->u.sym) : NULL;
    if (sym == NULL || sym->kind != MS_SYMBOL_TYPE) { reject_const(pass, expr->pos); return false; }
    return true;
  }
  case MS_E_NAME: {
    const MsSymbol *sym = find_const_symbol(pass, expr->u.sym);
    if (sym != NULL && !symbol_is_constant(sym)) {
      ms_check_reportf(pass->program, pass->module, expr->pos, MS_CHECK_TYPE,
                       "a constant can refer only to other constants, but %N is a %s; compute the value in a function",
                       expr->u.sym, ms_symbol_description(pass->module, sym));
      return false;
    }
    return true;
  }
  case MS_E_APPLY: case MS_E_INDEX: case MS_E_PROBE: case MS_E_LAMBDA: case MS_E_CALL: case MS_E_MATCH:
    reject_const(pass, expr->pos);
    return false;
  }
  return false;
}

static void visit_const(Constants *pass, MsSymbolId id);

static void walk_references(Constants *pass, const MsExpr *expr) {
  switch ((MsExprKind)expr->kind) {
  case MS_E_NAME: {
    const MsSymbol *sym = find_const_symbol(pass, expr->u.sym);
    if (sym != NULL && symbol_is_constant(sym) && sym->module == pass->module) visit_const(pass, (MsSymbolId)(sym - pass->program->symbols.ptr));
    return;
  }
  case MS_E_MEMBER: walk_references(pass, expr->u.member.left); return;
  case MS_E_UNARY: walk_references(pass, expr->u.bin.left); return;
  case MS_E_BINARY: walk_references(pass, expr->u.bin.left); walk_references(pass, expr->u.bin.right); return;
  case MS_E_LIST: for (uint32_t i = 0; i < expr->u.list.len; i++) walk_references(pass, expr->u.list.ptr[i]); return;
  case MS_E_MAP:
    for (uint32_t i = 0; i < expr->u.map.len; i++) { walk_references(pass, expr->u.map.ptr[i].key); walk_references(pass, expr->u.map.ptr[i].value); }
    return;
  case MS_E_TEXT:
    for (uint32_t i = 0; i < expr->u.text.len; i++) if (expr->u.text.ptr[i].expr != NULL) walk_references(pass, expr->u.text.ptr[i].expr);
    return;
  case MS_E_NUMBER: case MS_E_BOOL: case MS_E_VOID: case MS_E_APPLY: case MS_E_INDEX: case MS_E_PROBE:
  case MS_E_LAMBDA: case MS_E_CALL: case MS_E_MATCH: return;
  }
}

static void visit_const(Constants *pass, MsSymbolId id) {
  if (pass->state[id] == 1) {
    if (!pass->reported[id]) {
      pass->reported[id] = true;
      const MsSymbol *sym = &pass->program->symbols.ptr[id];
      ms_check_reportf(pass->program, pass->module, sym->decl->pos, MS_CHECK_TYPE,
                       "constant %N depends on itself; break the cycle or compute the value in a function", sym->name);
    }
    return;
  }
  if (pass->state[id] == 2) return;
  pass->state[id] = 1;
  walk_references(pass, pass->program->symbols.ptr[id].decl->u.konst.value);
  pass->state[id] = 2;
}

void ms_check_constants(MsCheckProgram *program, uint32_t module) {
  Constants pass = {.program = program, .module = module};
  const MsModuleInfo *info = &program->modules.ptr[module];
  bool has_const = false;
  for (uint32_t i = 0; i < info->tree->ndecls; i++) {
    if (info->tree->decls[i]->kind == MS_D_CONST) { has_const = true; (void)acceptable(&pass, info->tree->decls[i]->u.konst.value); }
  }
  if (!has_const) return;
  pass.state = MS_ARENA_NEW_ARRAY(&program->arena, uint8_t, program->symbols.len);
  pass.reported = MS_ARENA_NEW_ARRAY(&program->arena, bool, program->symbols.len);
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    if (symbol_is_constant(&program->symbols.ptr[id])) visit_const(&pass, id);
  }
}
