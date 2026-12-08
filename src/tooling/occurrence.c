/* Owns occurrence.h. One pass per kind of occurrence, in the order of the oracle's builder: declarations, parameter
 * and binding sites, methods, written types, type parameters, then uses. Entries are sorted and de-duplicated at the
 * end, so the first one added for a (file, offset, key) wins. */
#include "tooling/occurrence.h"
#include "tooling/occurrence_private.h"

#include "base/message.h"
#include "base/sort.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/walk.h"
#include "tooling/inspect.h"



MsSpan ms_occ_name_text(const Builder *b, MsName name) {
  return ms_names_span(b->program->names, name);
}

MsSpan ms_occ_module_file(const Builder *b, uint32_t module) {
  return ms_occ_name_text(b, b->program->modules.ptr[module].file);
}

static bool identifier_byte(uint8_t byte) {
  return byte == '_' || (byte >= '0' && byte <= '9') || (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') || byte >= 0x80;
}

/* Lowered suffixes and omitted arguments have checked facts but no name token. */
static bool written_name(MsSpan source, uint32_t offset, MsSpan name) {
  const size_t end = (size_t)offset + name.len;
  if (name.len == 0 || end > source.len || !ms_span_equal(ms_span_of(source.ptr + offset, name.len), name)) {
    return false;
  }
  return end == source.len || !identifier_byte(source.ptr[end]);
}

/* A declaration's name on the line after `offset` (a newline exactly at `offset` is skipped): the position of the
 * header's declared name, whatever precedes it. Falls back to `offset`. */
static uint32_t header(MsSpan source, uint32_t offset, MsSpan name) {
  size_t start = offset;
  if (start < source.len && source.ptr[start] == '\r' && start + 1 < source.len && source.ptr[start + 1] == '\n') {
    start += 2;
  } else if (start < source.len && source.ptr[start] == '\n') {
    start += 1;
  }
  size_t at = start;
  while (at < source.len && source.ptr[at] != '\n') {
    const uint8_t byte = source.ptr[at];
    if (byte == '"' || byte == '\'') {
      at++;
      while (at < source.len && source.ptr[at] != byte && source.ptr[at] != '\n') {
        at += source.ptr[at] == '\\' ? 2 : 1;
      }
      at++;
    } else if (byte == '/' && at + 1 < source.len && source.ptr[at + 1] == '/') {
      break;
    } else if (identifier_byte(byte) && !(byte >= '0' && byte <= '9')) {
      const size_t from = at;
      while (at < source.len && identifier_byte(source.ptr[at])) {
        at++;
      }
      if (ms_span_equal(ms_span_of(source.ptr + from, at - from), name)) {
        return (uint32_t)from;
      }
    } else {
      at++;
    }
  }
  return offset;
}

/* ---- keys ---- */

MsSpan ms_occ_symbol_key(const Builder *b, MsSymbolId id) {
  if (id == 0) {
    return (MsSpan){0};
  }
  const MsSymbol *symbol = &b->program->symbols.ptr[id];
  if (symbol->decl == NULL) {
    return ms_message_format(b->arena, "native:%S", ms_occ_name_text(b, symbol->id));
  }
  return ms_message_format(b->arena, "symbol:%S:%u", ms_occ_module_file(b, symbol->module), symbol->decl->pos.offset);
}

/* The symbol a nominal type was declared by, or 0. */
MsSymbolId ms_occ_type_symbol(const Builder *b, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&b->program->types, ty);
  if (ty == MS_TY_NONE || row->def == 0 || row->kind == MS_TY_VARIABLE) {
    return 0;
  }
  return ms_defs_get(&b->program->defs, row->def)->symbol;
}

static MsSymbolId symbol_of_ref(const Builder *b, const MsRef *ref) {
  if (ref->decl.module >= b->program->user_modules || ref->decl.node == 0) {
    const MsModuleInfo *info = ref->decl.module < b->program->modules.len ? &b->program->modules.ptr[ref->decl.module] : NULL;
    if (info == NULL || ref->decl.node == 0 || ref->decl.node >= info->tree->node_count) {
      return 0;
    }
    for (size_t index = 1; index < b->program->symbols.len; index++) {
      const MsSymbol *symbol = &b->program->symbols.ptr[index];
      if (symbol->module == ref->decl.module && symbol->decl != NULL && symbol->decl->id == ref->decl.node) {
        return (MsSymbolId)index;
      }
    }
    return 0;
  }
  return b->symbol_at[ref->decl.module][ref->decl.node];
}

/* ---- adding ---- */

void ms_occ_add(Builder *b, MsSpan key, MsSpan name, uint32_t module, uint32_t offset, bool declaration, bool write, MsTy ty,
                MsSymbolId symbol, bool method) {
  if (key.len == 0 || !written_name(b->program->modules.ptr[module].source, offset, name)) {
    return;
  }
  ms_occurrences_push(b->arena, &b->out,
                      (MsOccurrence){.key = key, .name = name, .module = module, .offset = offset,
                                     .end = offset + (uint32_t)name.len, .declaration = declaration, .write = write,
                                     .ty = ty, .symbol = symbol, .method = method});
}

static MsSpan source_of(const Builder *b, uint32_t module) {
  return b->program->modules.ptr[module].source;
}

/* ---- methods ---- */

typedef struct Operation {
  MsName name;
  MsTy contract;
  const MsOperation *op;
  MsSpan key;
} Operation;

static const MsMethodEntry *method_entry(const Builder *b, uint32_t module, MsNode node) {
  if (module >= b->program->user_modules) {
    for (size_t index = 0; index < b->program->methods.len; index++) {
      const MsMethodEntry *entry = &b->program->methods.ptr[index];
      if (entry->module == module && entry->source->id == node) {
        return entry;
      }
    }
    return NULL;
  }
  return node < b->program->modules.ptr[module].tree->node_count ? b->method_at[module][node] : NULL;
}

/* The identity of an interface operation: its interface's declaration and its name. */
static MsSpan operation_key(const Builder *b, MsSymbolId interface, MsName name) {
  const MsSymbol *symbol = &b->program->symbols.ptr[interface];
  if (symbol->decl == NULL) {
    return (MsSpan){0};
  }
  return ms_message_format(b->arena, "operation:%S:%u:%S", ms_occ_module_file(b, symbol->module), symbol->decl->pos.offset, ms_occ_name_text(b, name));
}

/* A method's identity. A type satisfies an interface by having its operations with the exact signature, so such a
 * method shares the operation's identity: renaming one renames the interface and every type that meets it. */
static MsSpan method_key(Builder *b, const MsMethodEntry *entry) {
  MsCheckProgram *program = b->program;
  const MsTyKind kind = ms_ty_kind(&program->types, entry->receiver);
  if (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) {
    for (uint32_t module = 0; module < program->user_modules; module++) {
      const MsModule *tree = program->modules.ptr[module].tree;
      for (uint32_t at = 0; at < tree->ndecls; at++) {
        const MsDecl *decl = tree->decls[at];
        MsName declared = 0;
        if (decl->kind != MS_D_INTERFACE || !ms_decl_name(decl, &declared)) {
          continue;
        }
        const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].scope, declared);
        if (found == NULL || program->symbols.ptr[*found].decl != decl || program->symbols.ptr[*found].ty == MS_TY_NONE) {
          continue;
        }
        const MsSymbol *symbol = &program->symbols.ptr[*found];
        const MsDef *def = symbol->def == 0 ? NULL : ms_defs_get(&program->defs, symbol->def);
        for (size_t op = 0; def != NULL && op < def->operations.len; op++) {
          const MsOperation *operation = &def->operations.ptr[op];
          if (operation->name != entry->name) {
            continue;
          }
          const MsTy shown = ms_check_operation_type(program, symbol->ty, operation, entry->receiver);
          const size_t count = ms_ty_param_count(&program->types, entry->ty);
          if (shown != entry->ty || shown != operation->ty || ms_ty_param_count(&program->types, operation->ty) != count) {
            continue;
          }
          bool same = true;
          for (size_t index = 0; index < count; index++) {
            same = same && ms_ty_params(&program->types, entry->ty)[index].name == ms_ty_params(&program->types, operation->ty)[index].name;
          }
          if (same) {
            return operation_key(b, *found, operation->name);
          }
        }
      }
    }
  }
  return ms_message_format(b->arena, "method:%S:%u", ms_occ_module_file(b, entry->module), entry->source->pos.offset);
}

/* The type a parameter or field was written with: its checked fact, else the type its annotation resolved to. */
static MsTy written_type(const Builder *b, uint32_t module, const MsParam *param) {
  MsTy ty = ms_facts_type(&b->program->modules.ptr[module].facts, param->id);
  for (size_t at = 0; ty == MS_TY_NONE && param->ty != NULL && at < b->program->type_refs.len; at++) {
    const MsTypeRefRecord *written = &b->program->type_refs.ptr[at];
    if (written->module == module && written->node == param->ty->id) ty = written->ty;
  }
  return ty;
}

/* ---- declarations ---- */

static MsSymbolId declared_symbol(const Builder *b, uint32_t module, const MsDecl *decl) {
  MsName name = 0;
  if (!ms_decl_name(decl, &name)) {
    return 0;
  }
  const MsSymbolId *found = ms_scope_get(&b->program->modules.ptr[module].scope, name);
  return found != NULL && b->program->symbols.ptr[*found].decl == decl ? *found : 0;
}

static void declare_symbols(Builder *b, uint32_t module) {
  const MsModule *tree = b->program->modules.ptr[module].tree;
  const MsSpan source = source_of(b, module);
  for (uint32_t at = 0; at < tree->ndecls; at++) {
    const MsDecl *decl = tree->decls[at];
    const MsSymbolId id = declared_symbol(b, module, decl);
    if (id == 0) {
      continue;
    }
    const MsSymbol *symbol = &b->program->symbols.ptr[id];
    const MsSpan name = ms_occ_name_text(b, symbol->name);
    const MsSpan key = ms_occ_symbol_key(b, id);
    const MsTy value = decl->kind == MS_D_CONST && symbol->ty == MS_TY_NONE
                           ? ms_facts_type(&b->program->modules.ptr[module].facts, decl->u.konst.value->id)
                           : symbol->ty;
    ms_occ_add(b, key, name, module, header(source, decl->pos.offset, name), true, false, value, id, false);
    if (symbol->ty == MS_TY_NONE || symbol->def == 0) {
      continue;
    }
    const MsDef *def = ms_defs_get(&b->program->defs, symbol->def);
    if (decl->kind == MS_D_TYPE) {
      for (uint32_t index = 0; index < decl->u.type.fields.len; index++) {
        const MsParam *field = decl->u.type.fields.ptr[index];
        for (size_t slot = 0; slot < def->fields.len; slot++) {
          if (def->fields.ptr[slot].name == field->name) {
            ms_occ_add(b, ms_message_format(b->arena, "field:%S:%S", key, ms_occ_name_text(b, field->name)), ms_occ_name_text(b, field->name), module,
                field->pos.offset, true, false, def->fields.ptr[slot].ty, 0, false);
          }
        }
      }
    }
    if (decl->kind == MS_D_ENUM) {
      for (uint32_t index = 0; index < decl->u.enumeration.cases.len; index++) {
        const MsCase *kase = decl->u.enumeration.cases.ptr[index];
        const MsSpan case_name = ms_occ_name_text(b, kase->name);
        ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S", key, case_name), case_name, module, kase->pos.offset, true, false, symbol->ty, 0, false);
        for (uint32_t member = 0; member < kase->fields.len; member++) {
          const MsParam *field = kase->fields.ptr[member];
          ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S:%S", key, case_name, ms_occ_name_text(b, field->name)), ms_occ_name_text(b, field->name),
              module, field->pos.offset, true, false, written_type(b, module, field), 0, false);
        }
      }
    }
    if (decl->kind == MS_D_INTERFACE) {
      for (uint32_t index = 0; index < decl->u.iface.methods.len; index++) {
        const MsMethod *method = decl->u.iface.methods.ptr[index];
        for (size_t op = 0; op < def->operations.len; op++) {
          if (def->operations.ptr[op].name != method->func.name) {
            continue;
          }
          const MsSpan method_name = ms_occ_name_text(b, method->func.name);
          ms_occ_add(b, operation_key(b, id, method->func.name), method_name, module, header(source, method->pos.offset, method_name),
              true, false,
              ms_ty_replace(&b->program->types, def->operations.ptr[op].ty, symbol->ty,
                            resolver_primitive(b->program, MS_BUILTIN_SelfType)),
              0, true);
        }
      }
    }
  }
  for (uint32_t index = 0; index < tree->nimports; index++) {
    const MsImport *import = &tree->imports[index];
    const MsSymbolId *found = ms_scope_get(&b->program->modules.ptr[module].imports, import->local);
    if (found != NULL && *found != 0) {
      ms_occ_add(b, ms_occ_symbol_key(b, *found), ms_occ_name_text(b, import->local), module, import->local_pos.offset, false, false,
          b->program->symbols.ptr[*found].ty, *found, false);
      if (import->name_pos.offset != import->local_pos.offset) {
        /* `import sin as libm_sin`: the name the module exports is a mention of the same symbol. */
        ms_occ_add(b, ms_occ_symbol_key(b, *found), ms_occ_name_text(b, import->name), module, import->name_pos.offset, false, false,
            b->program->symbols.ptr[*found].ty, *found, false);
      }
    }
  }
}

/* ---- parameters and bindings ---- */

/* The identity of every parameter, field and lambda parameter, by the node that declares it. */
static void name_parameters(Builder *b, uint32_t module) {
  const MsModule *tree = b->program->modules.ptr[module].tree;
  for (uint32_t at = 0; at < tree->ndecls; at++) {
    const MsDecl *decl = tree->decls[at];
    if (decl->kind == MS_D_FN) {
      for (uint32_t index = 0; index < decl->u.fn.params.len; index++) {
        b->param_key[module][decl->u.fn.params.ptr[index]->id] =
            ms_message_format(b->arena, "parameter:%S:%u:%u", ms_occ_module_file(b, module), decl->pos.offset, index);
      }
    } else if (decl->kind == MS_D_TYPE) {
      const MsSymbolId id = declared_symbol(b, module, decl);
      for (uint32_t index = 0; id != 0 && index < decl->u.type.fields.len; index++) {
        const MsParam *field = decl->u.type.fields.ptr[index];
        b->param_key[module][field->id] = ms_message_format(b->arena, "field:%S:%S", ms_occ_symbol_key(b, id), ms_occ_name_text(b, field->name));
      }
    }
    const MsMethod *const *methods = NULL;
    uint32_t count = 0;
    if (decl->kind == MS_D_INTERFACE) {
      methods = (const MsMethod *const *)decl->u.iface.methods.ptr;
      count = decl->u.iface.methods.len;
    } else if (decl->kind == MS_D_IMPL) {
      methods = (const MsMethod *const *)decl->u.impl.methods.ptr;
      count = decl->u.impl.methods.len;
    }
    for (uint32_t method = 0; method < count; method++) {
      const MsParams params = methods[method]->func.params;
      for (uint32_t index = 0; index < params.len; index++) {
        b->param_key[module][params.ptr[index]->id] =
            ms_message_format(b->arena, "parameter:%S:%u:%u", ms_occ_module_file(b, module), methods[method]->pos.offset, index);
      }
    }
  }
}

/* The identity of the binding a ref names. */
static MsSpan binding_key(const Builder *b, const MsRef *ref) {
  if (ref->kind == MS_REF_PARAM) {
    const MsSpan known = ref->decl.node < b->program->modules.ptr[ref->decl.module].tree->node_count
                             ? b->param_key[ref->decl.module][ref->decl.node]
                             : (MsSpan){0};
    if (known.len != 0) {
      return known;
    }
  }
  return ms_message_format(b->arena, "binding:%u:%u:%u", ref->decl.module, ref->decl.node, ref->local);
}

static void declare_local(Builder *b, MsName name, MsPos pos, uint32_t offset, const MsRef *ref, MsTy ty) {
  (void)pos;
  ms_occ_add(b, binding_key(b, ref), ms_occ_name_text(b, name), b->module, offset, true, false, ty, 0, false);
}

static void declare_pattern(Builder *b, const MsPattern *pattern) {
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  const MsRef *ref = ms_facts_ref(facts, pattern->id);
  if (pattern->kind == MS_P_NAME && ref != NULL && ref->kind == MS_REF_LOCAL) {
    declare_local(b, pattern->u.name, pattern->pos, pattern->pos.offset, ref, ms_facts_type(facts, pattern->id));
  } else if (pattern->kind == MS_P_LIST) {
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      declare_pattern(b, pattern->u.list.ptr[index]);
    }
  } else if (pattern->kind == MS_P_TYPE) {
    const MsTy record = ms_facts_type(facts, pattern->id);
    const MsSymbolId parent = ms_ty_kind(&b->program->types, record) == MS_TY_TYPE ? ms_occ_type_symbol(b, record) : 0;
    const MsSymbol *owner = parent != 0 ? &b->program->symbols.ptr[parent] : NULL;
    const MsDef *def = owner != NULL && owner->def != 0 ? ms_defs_get(&b->program->defs, owner->def) : NULL;
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      const MsPatternField *field = &pattern->u.fields.ptr[index];
      for (size_t slot = 0; def != NULL && slot < def->fields.len; slot++) {
        if (def->fields.ptr[slot].name != field->name) continue;
        const MsSpan name = ms_occ_name_text(b, field->name);
        ms_occ_add(b, ms_message_format(b->arena, "field:%S:%S", ms_occ_symbol_key(b, parent), name), name, b->module, field->pos.offset, false, false,
                   def->fields.ptr[slot].ty, 0, false);
      }
      declare_pattern(b, field->pattern);
    }
  }
}

static void bindings_stmt(void *context, const MsStmt *stmt) {
  Builder *b = context;
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  if (stmt->kind == MS_S_BIND) {
    declare_pattern(b, stmt->u.bind.pattern);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    declare_pattern(b, stmt->u.branch.binding);
  } else if (stmt->kind == MS_S_FOR) {
    const MsRef *ref = ms_facts_ref(facts, stmt->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL) {
      const MsSpan name = ms_occ_name_text(b, stmt->u.each.name);
      declare_local(b, stmt->u.each.name, stmt->pos, header(source_of(b, b->module), stmt->pos.offset, name), ref,
                    ms_facts_type(facts, stmt->id));
    }
  }
}

/* The type the checker gave the local `name` declared at `offset` of the module being walked. */
static MsTy record_type(const Builder *b, MsName name, uint32_t offset) {
  for (size_t index = 0; index < b->program->bindings.len; index++) {
    const MsLocalRecord *record = &b->program->bindings.ptr[index];
    if (record->module == b->module && record->pos.offset == offset && record->name == name) {
      return record->ty;
    }
  }
  return MS_TY_NONE;
}

static void bindings_expr(void *context, const MsExpr *expr) {
  Builder *b = context;
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  if (expr->kind == MS_E_LAMBDA) {
    for (uint32_t index = 0; index < expr->u.lambda.params.len; index++) {
      const MsParam *param = expr->u.lambda.params.ptr[index];
      const MsRef ref = {.kind = MS_REF_PARAM, .decl = {b->module, param->id}};
      declare_local(b, param->name, param->pos, param->pos.offset, &ref, ms_facts_type(facts, param->id));
    }
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
      const MsArm *arm = expr->u.match.arms.ptr[index];
      const MsRef *first = ms_facts_ref(facts, arm->id);
      for (uint32_t at = 0; first != NULL && at < arm->bindings.len; at++) {
        const MsRef ref = {.kind = MS_REF_LOCAL, .decl = {b->module, arm->bindings.ptr[at].id}, .local = first->local + at};
        const MsSpan name = ms_occ_name_text(b, arm->bindings.ptr[at].name);
        if (ms_span_is_text(name, "_")) {
          continue;
        }
        ms_occ_add(b, binding_key(b, &ref), name, b->module, header(source_of(b, b->module), arm->pos.offset, name), true, false,
            record_type(b, arm->bindings.ptr[at].name, arm->pos.offset), 0, false);
      }
    }
  }
}

/* The parameters a function declares. A function with no body (an extern or a stub) is never walked, so its parameters
 * have no checked facts: they take the type of the function's signature instead. */
static void declare_parameters(Builder *b, uint32_t module, const MsParams params, MsTy signature) {
  const MsFacts *facts = &b->program->modules.ptr[module].facts;
  const MsTyTable *types = &b->program->types;
  const bool listed = signature != MS_TY_NONE && ms_ty_kind(types, signature) == MS_TY_FUNCTION && ms_ty_param_count(types, signature) == params.len;
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    const MsRef ref = {.kind = MS_REF_PARAM, .decl = {module, param->id}};
    MsTy ty = ms_facts_type(facts, param->id);
    if (ty == MS_TY_NONE && listed) ty = ms_ty_params(types, signature)[index].ty;
    if (ty == MS_TY_NONE) ty = written_type(b, module, param); /* an operation of an interface */
    ms_occ_add(b, binding_key(b, &ref), ms_occ_name_text(b, param->name), module, param->pos.offset, true, false, ty, 0, false);
  }
}

static void declare_bindings(Builder *b, uint32_t module) {
  b->module = module;
  const MsModule *tree = b->program->modules.ptr[module].tree;
  const MsVisitor visitor = {.ctx = b, .stmt = bindings_stmt, .expr = bindings_expr};
  for (uint32_t at = 0; at < tree->ndecls; at++) {
    const MsDecl *decl = tree->decls[at];
    if (decl->kind == MS_D_FN) {
      const MsSymbolId *symbol = ms_scope_get(&b->program->modules.ptr[module].scope, decl->u.fn.name);
      declare_parameters(b, module, decl->u.fn.params, symbol != NULL ? b->program->symbols.ptr[*symbol].ty : MS_TY_NONE);
    } else if (decl->kind == MS_D_INTERFACE || decl->kind == MS_D_IMPL) {
      const bool iface = decl->kind == MS_D_INTERFACE;
      const uint32_t count = iface ? decl->u.iface.methods.len : decl->u.impl.methods.len;
      for (uint32_t method = 0; method < count; method++) {
        declare_parameters(b, module, (iface ? decl->u.iface.methods.ptr[method] : decl->u.impl.methods.ptr[method])->func.params, MS_TY_NONE);
      }
    }
    ms_walk_decl(&visitor, decl);
  }
}

static void declare_methods(Builder *b) {
  for (size_t index = 0; index < b->program->methods.len; index++) {
    const MsMethodEntry *entry = &b->program->methods.ptr[index];
    if (entry->module >= b->program->user_modules) {
      continue;
    }
    const MsSpan name = ms_occ_name_text(b, entry->source->func.name);
    ms_occ_add(b, method_key(b, entry), name, entry->module, header(source_of(b, entry->module), entry->source->pos.offset, name), true,
        false, entry->ty, 0, true);
  }
}

/* ---- uses ---- */

static const MsCall *call_of(const Builder *b, const MsExpr *expr) {
  return ms_facts_call(&b->program->modules.ptr[b->module].facts, expr->id);
}

static void use_name(Builder *b, const MsExpr *expr, const MsRef *ref, MsTy ty, bool write) {
  const MsSpan name = ms_occ_name_text(b, expr->u.sym);
  if (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM) {
    ms_occ_add(b, binding_key(b, ref), name, b->module, expr->pos.offset, false, write, ty, 0, false);
    return;
  }
  if (ref->kind == MS_REF_CASE) {
    const MsSymbolId parent = ms_occ_type_symbol(b, ref->owner);
    if (parent == 0) {
      return;
    }
    if (b->program->symbols.ptr[parent].module >= b->program->user_modules) {
      ms_occ_add(b, ms_message_format(b->arena, "native:%S", name), name, b->module, expr->pos.offset, false, write, ty, 0, false);
    } else {
      ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S", ms_occ_symbol_key(b, parent), name), name, b->module, expr->pos.offset, false, false,
          ref->owner, 0, false);
    }
    return;
  }
  const MsSymbolId symbol = symbol_of_ref(b, ref);
  if (symbol != 0 && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_CONSTANT || ref->kind == MS_REF_TYPE || ref->kind == MS_REF_NATIVE)) {
    /* A generic function written with type arguments (`f[Int]`) has no type of its own at the name: the application has. */
    ms_occ_add(b, ms_occ_symbol_key(b, symbol), name, b->module, expr->pos.offset, false, write, ty != MS_TY_NONE ? ty : b->program->symbols.ptr[symbol].ty,
               symbol, false);
  }
}

/* The operation a native method is: the interface of the standard module whose method node the ref names. */
static MsSpan native_operation_key(const Builder *b, const MsRef *ref, MsName name) {
  for (size_t index = 1; index < b->program->symbols.len; index++) {
    const MsSymbol *symbol = &b->program->symbols.ptr[index];
    if (symbol->module != ref->decl.module || symbol->decl == NULL || symbol->decl->kind != MS_D_INTERFACE) {
      continue;
    }
    for (uint32_t at = 0; at < symbol->decl->u.iface.methods.len; at++) {
      if (symbol->decl->u.iface.methods.ptr[at]->id == ref->decl.node) {
        return operation_key(b, (MsSymbolId)index, name);
      }
    }
  }
  return (MsSpan){0};
}

static void use_member(Builder *b, const MsExpr *expr, const MsRef *ref, MsTy ty, bool write) {
  const MsSpan name = ms_occ_name_text(b, expr->u.member.name);
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  if (ref->kind == MS_REF_FIELD) {
    MsTy receiver = ms_facts_type(facts, expr->u.member.left->id);
    /* A value narrowed by `!= null` keeps its optional type in the facts; the field belongs to the payload. */
    if (ms_ty_is(&b->program->types, receiver, MS_BUILTIN_Nullable) && ms_ty_arg_count(&b->program->types, receiver) == 1) {
      receiver = ms_ty_args(&b->program->types, receiver)[0];
    }
    /* A field read or written through a C pointer belongs to the C struct it points at. */
    if ((ms_ty_is(&b->program->types, receiver, MS_BUILTIN_Ptr) || ms_ty_is(&b->program->types, receiver, MS_BUILTIN_ConstPtr)) &&
        ms_ty_arg_count(&b->program->types, receiver) == 1) {
      receiver = ms_ty_args(&b->program->types, receiver)[0];
    }
    const MsSymbolId parent = ms_ty_kind(&b->program->types, receiver) == MS_TY_TYPE ? ms_occ_type_symbol(b, receiver) : 0;
    if (parent != 0) {
      ms_occ_add(b, ms_message_format(b->arena, "field:%S:%S", ms_occ_symbol_key(b, parent), name), name, b->module, expr->pos.offset, false, write,
          ty, 0, false);
    }
  } else if (ref->kind == MS_REF_CASE) {
    const MsSymbolId parent = ms_occ_type_symbol(b, ref->owner);
    if (parent != 0) {
      ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S", ms_occ_symbol_key(b, parent), name), name, b->module, expr->pos.offset, false, false, ty, 0,
          false);
    }
  } else if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_NATIVE || ref->kind == MS_REF_OPERATION) {
    MsSpan key = {0};
    if (ref->kind == MS_REF_OPERATION) {
      key = native_operation_key(b, ref, expr->u.member.name);
    } else {
      const MsMethodEntry *entry = method_entry(b, ref->decl.module, ref->decl.node);
      key = entry != NULL ? method_key(b, entry) : native_operation_key(b, ref, expr->u.member.name);
    }
    ms_occ_add(b, key, name, b->module, expr->pos.offset, false, write, ty, 0, true);
  }
}

static const MsExpr *peel_apply(const MsExpr *expr) {
  while (expr->kind == MS_E_APPLY) {
    expr = expr->u.apply.left;
  }
  return expr;
}

/* The labels of a constructor call (`Shape.Circle(radius: 3)`) name fields of the case. */
static void case_labels(Builder *b, const MsExpr *call, MsSymbolId parent, MsName case_name) {
  const MsSymbol *owner = &b->program->symbols.ptr[parent];
  const MsDef *def = owner->def == 0 ? NULL : ms_defs_get(&b->program->defs, owner->def);
  for (size_t at = 0; def != NULL && at < def->cases.len; at++) {
    if (def->cases.ptr[at].name != case_name) continue;
    for (uint32_t index = 0; index < call->u.call.args.len; index++) {
      const MsArg *arg = &call->u.call.args.ptr[index];
      for (size_t slot = 0; arg->has_name && slot < def->cases.ptr[at].fields.len; slot++) {
        if (def->cases.ptr[at].fields.ptr[slot].name != arg->name) continue;
        const MsSpan label = ms_occ_name_text(b, arg->name);
        ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S:%S", ms_occ_symbol_key(b, parent), ms_occ_name_text(b, case_name), label), label, b->module,
                   arg->pos.offset, false, false, def->cases.ptr[at].fields.ptr[slot].ty, 0, false);
      }
    }
  }
}

/* The constructor a call builds: its case, its type, and the labels of its arguments. */
static void use_call(Builder *b, const MsExpr *expr, MsTy ty) {
  const MsCall *call = call_of(b, expr);
  if (call == NULL) {
    return;
  }
  const MsExpr *callee = expr->u.call.callee;
  if (callee->kind == MS_E_APPLY && callee->u.apply.left->kind == MS_E_MEMBER &&
      (call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_NATIVE ||
       call->callee.kind == MS_REF_OPERATION)) {
    use_member(b, callee->u.apply.left, &call->callee, call->callee_ty, false);
  }
  if (call->callee.kind == MS_REF_CASE) {
    const MsSymbolId parent = ms_occ_type_symbol(b, call->callee.owner);
    const MsExpr *written = peel_apply(callee);
    const bool member = written->kind == MS_E_MEMBER;
    if (parent != 0 && (member || written->kind == MS_E_NAME)) {
      const MsName case_name = member ? written->u.member.name : written->u.sym;
      ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S", ms_occ_symbol_key(b, parent), ms_occ_name_text(b, case_name)), ms_occ_name_text(b, case_name),
          b->module, written->pos.offset, false, false, ty, 0, false);
      if (!member) {
        /* A constructor named bare (`ok`, `Node`) is also a symbol of its own in the oracle's index: the standard
         * one's native, a project one's enum. */
        const bool user = b->program->symbols.ptr[parent].module < b->program->user_modules;
        ms_occ_add(b, user ? ms_occ_symbol_key(b, parent) : ms_message_format(b->arena, "native:%S", ms_occ_name_text(b, case_name)),
                   ms_occ_name_text(b, case_name), b->module, written->pos.offset, false, false, ty, user ? parent : 0, false);
      }
      const MsExpr *root = member ? peel_apply(written->u.member.left) : NULL;
      if (root != NULL && root->kind == MS_E_NAME) {
        ms_occ_add(b, ms_occ_symbol_key(b, parent), ms_occ_name_text(b, root->u.sym), b->module, root->pos.offset, false, false, ty, parent, false);
      }
      case_labels(b, expr, parent, case_name);
    }
    return;
  }
  if (call->callee.kind == MS_REF_TYPE) {
    MsSymbolId parent = symbol_of_ref(b, &call->callee);
    parent = parent != 0 ? parent : ms_occ_type_symbol(b, ty); /* a native type has no declaration node */
    const MsDef *def = parent == 0 || b->program->symbols.ptr[parent].def == 0 ? NULL : ms_defs_get(&b->program->defs, b->program->symbols.ptr[parent].def);
    const MsExpr *left = peel_apply(callee);
    if (left->kind == MS_E_NAME && parent != 0) {
      ms_occ_add(b, ms_occ_symbol_key(b, parent), ms_occ_name_text(b, left->u.sym), b->module, left->pos.offset, false, false, ty, parent, false);
    }
    for (uint32_t index = 0; def != NULL && index < expr->u.call.args.len; index++) {
      const MsArg *arg = &expr->u.call.args.ptr[index];
      for (size_t slot = 0; arg->has_name && slot < def->fields.len; slot++) {
        if (def->fields.ptr[slot].name == arg->name) {
          const size_t count = ms_ty_arg_count(&b->program->types, ty) < def->variables.len ? ms_ty_arg_count(&b->program->types, ty)
                                                                                           : def->variables.len;
          const MsTy field = ms_ty_subst(&b->program->types, def->fields.ptr[slot].ty, def->variables.ptr,
                                         ms_ty_args(&b->program->types, ty), count);
          ms_occ_add(b, ms_message_format(b->arena, "field:%S:%S", ms_occ_symbol_key(b, parent), ms_occ_name_text(b, arg->name)), ms_occ_name_text(b, arg->name),
              b->module, arg->pos.offset, false, false, field, 0, false);
        }
      }
    }
    /* A native type declares no fields: the label of `Bytes(values: [1])` has the type of what it labels. */
    for (uint32_t index = 0; def != NULL && def->fields.len == 0 && index < expr->u.call.args.len; index++) {
      const MsArg *arg = &expr->u.call.args.ptr[index];
      if (!arg->has_name) continue;
      ms_occ_add(b, ms_message_format(b->arena, "field:%S:%S", ms_occ_symbol_key(b, parent), ms_occ_name_text(b, arg->name)), ms_occ_name_text(b, arg->name),
          b->module, arg->pos.offset, false, false, ms_facts_type(&b->program->modules.ptr[b->module].facts, arg->value->id), 0, false);
    }
    return;
  }
  /* A prelude constructor (`ok`, `error`, `some`) builds a case of the type it returns. */
  const MsSymbolId parent = call->constructor ? ms_occ_type_symbol(b, ty) : 0;
  const MsExpr *named = peel_apply(callee);
  if (parent != 0 && named->kind == MS_E_NAME) {
    ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S", ms_occ_symbol_key(b, parent), ms_occ_name_text(b, named->u.sym)), ms_occ_name_text(b, named->u.sym),
        b->module, named->pos.offset, false, false, ty, 0, false);
  }
}

/* A match path names a case of the scrutinee's alternative: it bypasses expression inference, so the case comes from
 * the scrutinee's type. */
static void match_case(Builder *b, MsTy ty, const MsExpr *path) {
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  if (ty == MS_TY_NONE || ms_ty_kind(&b->program->types, ty) != MS_TY_ALTERNATIVE) {
    return;
  }
  const MsSymbolId parent = ms_occ_type_symbol(b, ty);
  if (parent == 0) {
    return;
  }
  MsName name = 0;
  if (path->kind == MS_E_NAME) {
    name = path->u.sym;
  } else if (path->kind == MS_E_MEMBER) {
    const MsExpr *qualifier = peel_apply(path->u.member.left);
    if (qualifier->kind != MS_E_NAME) {
      return;
    }
    /* A match path bypasses inference, so its qualifier has no ref: read it from the module's scope. */
    const MsRef *ref = ms_facts_ref(facts, qualifier->id);
    const bool resolved = ref != NULL && ref->kind != MS_REF_NONE;
    MsSymbolId named = resolved ? symbol_of_ref(b, ref) : 0;
    if (!resolved) {
      const MsModuleInfo *info = &b->program->modules.ptr[b->module];
      const MsSymbolId *found = ms_scope_get(&info->scope, qualifier->u.sym);
      found = found != NULL ? found : ms_scope_get(&info->imports, qualifier->u.sym);
      named = found != NULL ? *found : 0;
    }
    if (named != parent) {
      return;
    }
    name = path->u.member.name;
    ms_occ_add(b, ms_occ_symbol_key(b, parent), ms_occ_name_text(b, qualifier->u.sym), b->module, qualifier->pos.offset, false, false, ty, parent, false);
  } else {
    return;
  }
  const MsDef *def = ms_defs_get(&b->program->defs, b->program->symbols.ptr[parent].def);
  for (size_t index = 0; index < def->cases.len; index++) {
    if (def->cases.ptr[index].name == name) {
      ms_occ_add(b, ms_message_format(b->arena, "case:%S:%S", ms_occ_symbol_key(b, parent), ms_occ_name_text(b, name)), ms_occ_name_text(b, name), b->module,
          path->pos.offset, false, false, ty, 0, false);
      return;
    }
  }
}

/* A match path over an interface value names the type it tests for. */
static void match_type(Builder *b, MsTy scrutinee, const MsExpr *path) {
  if (path->kind != MS_E_NAME || scrutinee == MS_TY_NONE || ms_ty_kind(&b->program->types, scrutinee) != MS_TY_CONTRACT) {
    return;
  }
  const MsModuleInfo *info = &b->program->modules.ptr[b->module];
  const MsSymbolId *found = ms_scope_get(&info->scope, path->u.sym);
  if (found == NULL) {
    found = ms_scope_get(&info->imports, path->u.sym);
  }
  if (found == NULL || *found == 0 || b->program->symbols.ptr[*found].kind != MS_SYMBOL_TYPE) {
    return;
  }
  ms_occ_add(b, ms_occ_symbol_key(b, *found), ms_occ_name_text(b, path->u.sym), b->module, path->pos.offset, false, false, b->program->symbols.ptr[*found].ty, *found,
      false);
}

/* Argument labels resolve to the parameters of a callee with a body, whichever module declares it. */
static void use_labels(Builder *b, const MsExpr *expr) {
  const MsCall *call = call_of(b, expr);
  const bool function = call != NULL && (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_NATIVE); /* an extern is a native */
  if (call == NULL || (!function && call->callee.kind != MS_REF_METHOD) || call->callee.decl.node == 0) {
    return;
  }
  const uint32_t home = call->callee.decl.module;
  const MsParams *params = NULL;
  uint32_t declared_at = 0;
  if (function) {
    const MsModule *tree = b->program->modules.ptr[home].tree;
    for (uint32_t at = 0; at < tree->ndecls; at++) {
      if (tree->decls[at]->id == call->callee.decl.node && tree->decls[at]->kind == MS_D_FN) {
        params = &tree->decls[at]->u.fn.params;
        declared_at = tree->decls[at]->pos.offset;
      }
    }
  } else {
    const MsMethodEntry *entry = method_entry(b, home, call->callee.decl.node);
    params = entry == NULL ? NULL : &entry->source->func.params;
    declared_at = entry == NULL ? 0 : entry->source->pos.offset;
  }
  const MsFacts *owner = &b->program->modules.ptr[home].facts;
  for (uint32_t index = 0; params != NULL && index < expr->u.call.args.len; index++) {
    const MsArg *arg = &expr->u.call.args.ptr[index];
    for (uint32_t at = 0; arg->has_name && at < params->len; at++) {
      if (params->ptr[at]->name == arg->name) {
        MsTy label = ms_facts_type(owner, params->ptr[at]->id);
        if (label == MS_TY_NONE) label = written_type(b, home, params->ptr[at]); /* an extern has no body to check */
        const MsSymbolId callee = symbol_of_ref(b, &call->callee);
        const MsTy signature = callee != 0 ? b->program->symbols.ptr[callee].ty : MS_TY_NONE;
        if (label == MS_TY_NONE && signature != MS_TY_NONE && ms_ty_kind(&b->program->types, signature) == MS_TY_FUNCTION &&
            ms_ty_param_count(&b->program->types, signature) == params->len) {
          label = ms_ty_params(&b->program->types, signature)[at].ty;
        }
        ms_occ_add(b, ms_message_format(b->arena, "parameter:%S:%u:%u", ms_occ_module_file(b, home), declared_at, at), ms_occ_name_text(b, arg->name),
            b->module, arg->pos.offset, false, false, label, 0, false);
      }
    }
  }
}

static void uses_expr(void *context, const MsExpr *expr) {
  Builder *b = context;
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  const MsTy ty = ms_facts_type(facts, expr->id);
  const bool write = b->assigned[b->module][expr->id];
  if (expr->kind == MS_E_NAME && ref != NULL) {
    use_name(b, expr, ref, ty, write);
  } else if (expr->kind == MS_E_MEMBER && ref != NULL) {
    use_member(b, expr, ref, ty, write);
  } else if (expr->kind == MS_E_CALL) {
    use_call(b, expr, ty);
    use_labels(b, expr);
  } else if (expr->kind == MS_E_MATCH) {
    for (uint32_t index = 0; index < expr->u.match.arms.len; index++) {
      const MsArm *arm = expr->u.match.arms.ptr[index];
      const MsTy scrutinee = ms_facts_type(facts, expr->u.match.scrutinee->id);
      const bool optional = ms_ty_is(&b->program->types, scrutinee, MS_BUILTIN_Nullable) && ms_ty_arg_count(&b->program->types, scrutinee) == 1;
      if (optional) {
        /* An arm over an optional names a case of the value it holds: `match node { Leaf(x) => ... }`. */
        match_case(b, ms_ty_args(&b->program->types, scrutinee)[0], arm->path);
      } else if (!arm->from_if) {
        match_case(b, scrutinee, arm->path);
        match_type(b, scrutinee, arm->path);
      }
    }
  }
}

static void uses_stmt(void *context, const MsStmt *stmt) {
  Builder *b = context;
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  if (stmt->kind != MS_S_ASSIGN) {
    return;
  }
  if (stmt->u.assign.target != NULL) {
    b->assigned[b->module][stmt->u.assign.target->id] = true;
    return;
  }
  const MsRef *ref = ms_facts_ref(facts, stmt->id);
  if (ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
    ms_occ_add(b, binding_key(b, ref), ms_occ_name_text(b, stmt->u.assign.name), b->module, stmt->pos.offset, false, true, ms_facts_type(facts, stmt->id), 0,
        false);
  }
}

static void declare_uses(Builder *b, uint32_t module) {
  b->module = module;
  const MsModule *tree = b->program->modules.ptr[module].tree;
  const MsVisitor visitor = {.ctx = b, .stmt = uses_stmt, .expr = uses_expr};
  for (uint32_t at = 0; at < tree->ndecls; at++) {
    ms_walk_decl(&visitor, tree->decls[at]);
  }
}

/* ---- the index ---- */

static int64_t compare_occurrence(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const Builder *b = (const Builder *)(const void *)env;
  const MsOccurrence *x = (const MsOccurrence *)(const void *)left;
  const MsOccurrence *y = (const MsOccurrence *)(const void *)right;
  const int files = ms_span_compare(ms_occ_module_file(b, x->module), ms_occ_module_file(b, y->module));
  if (files != 0) {
    return files;
  }
  if (x->offset != y->offset) {
    return x->offset < y->offset ? -1 : 1;
  }
  return ms_span_compare(x->key, y->key);
}

static void index_tables(Builder *b) {
  MsCheckProgram *program = b->program;
  const size_t modules = program->user_modules;
  b->symbol_at = MS_ARENA_NEW_ARRAY(b->arena, MsSymbolId *, modules);
  b->method_at = MS_ARENA_NEW_ARRAY(b->arena, const MsMethodEntry **, modules);
  b->param_key = MS_ARENA_NEW_ARRAY(b->arena, MsSpan *, modules);
  b->written = MS_ARENA_NEW_ARRAY(b->arena, MsTy *, modules);
  b->assigned = MS_ARENA_NEW_ARRAY(b->arena, bool *, modules);
  for (size_t module = 0; module < modules; module++) {
    const uint32_t nodes = program->modules.ptr[module].tree->node_count + 1;
    b->symbol_at[module] = MS_ARENA_NEW_ARRAY(b->arena, MsSymbolId, nodes);
    b->method_at[module] = MS_ARENA_NEW_ARRAY(b->arena, const MsMethodEntry *, nodes);
    b->param_key[module] = MS_ARENA_NEW_ARRAY(b->arena, MsSpan, nodes);
    b->written[module] = MS_ARENA_NEW_ARRAY(b->arena, MsTy, nodes);
    b->assigned[module] = MS_ARENA_NEW_ARRAY(b->arena, bool, nodes);
  }
  for (size_t module = 0; module < modules; module++) {
  }
  for (size_t index = 1; index < program->symbols.len; index++) {
    const MsSymbol *symbol = &program->symbols.ptr[index];
    if (symbol->module < modules && symbol->decl != NULL) {
      b->symbol_at[symbol->module][symbol->decl->id] = (MsSymbolId)index;
    }
  }
  for (size_t index = 0; index < program->methods.len; index++) {
    const MsMethodEntry *entry = &program->methods.ptr[index];
    if (entry->module < modules) {
      b->method_at[entry->module][entry->source->id] = entry;
    }
  }
  for (size_t index = 0; index < program->type_refs.len; index++) {
    const MsTypeRefRecord *record = &program->type_refs.ptr[index];
    if (b->written[record->module][record->node] == MS_TY_NONE) {
      b->written[record->module][record->node] = record->ty; /* the signature pass resolved it first, in scope of its variables */
    }
  }
}

MsOccurrences ms_occurrence_index(MsArena *arena, MsCheckProgram *program) {
  return ms_occurrence_index_with_types(arena, program, NULL);
}

MsOccurrences ms_occurrence_index_with_types(MsArena *arena, MsCheckProgram *program, MsWrittenTypes *written) {
  Builder b = {.arena = arena, .program = program, .written_out = written};
  index_tables(&b);
  for (uint32_t module = 0; module < program->user_modules; module++) {
    name_parameters(&b, module);
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    declare_symbols(&b, module);
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    declare_bindings(&b, module);
  }
  declare_methods(&b);
  for (uint32_t module = 0; module < program->user_modules; module++) {
    ms_occ_declare_types(&b, module);
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    ms_occ_declare_type_parameters(&b, module);
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    declare_uses(&b, module);
  }
  ms_sort((uint8_t *)b.out.ptr, b.out.len, sizeof(MsOccurrence), compare_occurrence, (uint8_t *)&b);
  MsOccurrences unique = {0};
  for (size_t index = 0; index < b.out.len; index++) {
    const MsOccurrence *current = &b.out.ptr[index];
    if (unique.len > 0) {
      const MsOccurrence *last = &unique.ptr[unique.len - 1];
      if (last->module == current->module && last->offset == current->offset && ms_span_equal(last->key, current->key)) {
        continue;
      }
    }
    ms_occurrences_push(arena, &unique, *current);
  }
  return unique;
}

/* ---- type hints ---- */

/* The length in UTF-16 code units of the UTF-8 text `bytes`. */
static size_t utf16_length(const uint8_t *bytes, size_t count) {
  size_t units = 0;
  for (size_t at = 0; at < count; at++) {
    const uint8_t byte = bytes[at];
    if ((byte & 0xC0U) == 0x80U) {
      continue; /* a continuation byte */
    }
    units += byte >= 0xF0U ? 2 : 1;
  }
  return units;
}

MsTypeHints ms_occurrence_type_hints(MsArena *arena, const MsCheckProgram *program, const MsOccurrences *index) {
  MsTypeHints hints = {0};
  uint32_t module = UINT32_MAX;
  size_t line = 0;
  size_t line_start = 0;
  size_t cursor = 0;
  for (size_t at = 0; at < index->len; at++) {
    const MsOccurrence *entry = &index->ptr[at];
    if (entry->ty == MS_TY_NONE || ms_ty_is_invalid(&program->types, entry->ty)) {
      continue;
    }
    const MsSpan source = program->modules.ptr[entry->module].source;
    if (entry->module != module || entry->offset < cursor) {
      module = entry->module;
      line = 0;
      line_start = 0;
      cursor = 0;
    }
    for (; cursor < entry->offset && cursor < source.len; cursor++) {
      if (source.ptr[cursor] == '\n') {
        line++;
        line_start = cursor + 1;
      }
    }
    MsStrBuild text = ms_strbuild_new();
    ms_ty_show(&text, program->names, &program->types, entry->ty);
    const MsSpan ty = ms_message_take_builder(arena, &text);
    ms_type_hints_push(arena, &hints,
                       (MsTypeHint){.file = ms_names_span(program->names, program->modules.ptr[entry->module].file), .ty = ty,
                                    .line = line, .col = utf16_length(source.ptr + line_start, entry->offset - line_start),
                                    .len = utf16_length(source.ptr + entry->offset, entry->end - entry->offset)});
  }
  return hints;
}

void ms_source_position(MsSpan source, size_t offset, size_t *line, size_t *column) {
  size_t start = 0;
  *line = 0;
  for (size_t at = 0; at < offset && at < source.len; at++) {
    if (source.ptr[at] == '\n') {
      (*line)++;
      start = at + 1;
    }
  }
  *column = utf16_length(source.ptr + start, (offset < source.len ? offset : source.len) - start);
}
