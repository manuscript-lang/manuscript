/* Owns occurrence.h. Module-level declarations first, then one walk per module for locals and uses, then methods, then
 * the written types and type parameters the checker recorded as it resolved them. Entries are sorted and
 * de-duplicated at the end, so the first one added for a (file, offset, identity) wins. */
#include "tooling/occurrence.h"

#include "base/map.h"
#include "base/sort.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/walk.h"

typedef struct Builder {
  MsArena *arena;
  MsCheckProgram *program;
  MsOccurrences out;
  MsIdentity *methods;      /* per method entry: its identity, once asked */
  uint32_t **type_at;       /* per user module and node: the record of the type written there + 1 */
  uint32_t module;          /* the module being walked */
  MsParams params;          /* the parameters or fields of the declaration being walked */
  MsIdentity param_owner;   /* a PARAMETER of the callable being walked, or a FIELD of the type; NONE outside both */
  const MsExpr *target;     /* the member the assignment being walked writes */
} Builder;

static MsName module_file(const Builder *b, uint32_t module) {
  return b->program->modules.ptr[module].file;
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

static void add(Builder *b, MsIdentity id, MsName written, uint32_t module, uint32_t offset, bool declaration, bool write, MsTy ty,
                MsSymbolId symbol) {
  const MsSpan name = ms_names_span(b->program->names, written);
  if (id.kind == MS_ID_NONE || !written_name(b->program->modules.ptr[module].source, offset, name)) {
    return;
  }
  ms_occurrences_push(b->arena, &b->out,
                      (MsOccurrence){.id = id, .name = name, .module = module, .offset = offset, .end = offset + (uint32_t)name.len,
                                     .declaration = declaration, .write = write, .ty = ty, .symbol = symbol});
}

/* ---- identities ---- */

static MsIdentity symbol_id(const Builder *b, MsSymbolId id) {
  if (id == 0) {
    return (MsIdentity){0};
  }
  const MsSymbol *symbol = &b->program->symbols.ptr[id];
  if (symbol->decl == NULL) {
    return (MsIdentity){.kind = MS_ID_NATIVE, .name = symbol->id};
  }
  return (MsIdentity){.kind = MS_ID_SYMBOL, .file = module_file(b, symbol->module), .offset = symbol->decl->pos.offset};
}

/* A member of the type `owner`: a field, a case, or with `sub` a payload field of the case. */
static MsIdentity member_id(const Builder *b, MsIdentityKind kind, MsSymbolId owner, MsName name, MsName sub) {
  MsIdentity id = symbol_id(b, owner);
  id.owner = id.kind == MS_ID_NATIVE ? id.name : MS_NAME_EMPTY;
  id.kind = (uint8_t)kind;
  id.name = name;
  id.sub = sub;
  return id;
}

/* An interface operation: its interface's declaration and its name. */
static MsIdentity operation_id(const Builder *b, MsSymbolId interface, MsName name) {
  MsIdentity id = symbol_id(b, interface);
  if (id.kind != MS_ID_SYMBOL) {
    return (MsIdentity){0};
  }
  id.kind = MS_ID_OPERATION;
  id.name = name;
  return id;
}

/* The symbol a nominal type was declared by, or 0. */
static MsSymbolId type_symbol(const Builder *b, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&b->program->types, ty);
  if (ty == MS_TY_NONE || row->def == 0 || row->kind == MS_TY_VARIABLE) {
    return 0;
  }
  return ms_defs_get(&b->program->defs, row->def)->symbol;
}

/* The symbol that declares the built-in type (a primitive, `Array` or `Simd`) written as `name`, in the standard library's
 * intrinsics.ms, or 0. */
static MsSymbolId builtin_symbol(const Builder *b, MsTy ty, MsName name) {
  if (ty == MS_TY_NONE || (ms_ty_kind(&b->program->types, ty) != MS_TY_PRIMITIVE && !ms_ty_is(&b->program->types, ty, MS_BUILTIN_Array) && !ms_ty_is(&b->program->types, ty, MS_BUILTIN_Simd))) {
    return 0;
  }
  const MsName file = ms_names_intern(b->program->names, ms_span_of_text("@std/intrinsics.ms"));
  for (uint32_t m = 0; m < b->program->modules.len; m++) {
    if (b->program->modules.ptr[m].id != file) continue;
    const MsSymbolId *found = ms_scope_get(&b->program->modules.ptr[m].scope, name);
    return found != NULL ? *found : 0;
  }
  return 0;
}

static MsSymbolId symbol_of_ref(const Builder *b, const MsRef *ref) {
  return ref->decl.node == 0 || ref->decl.module >= b->program->modules.len
             ? 0
             : ms_check_decl_symbol(b->program, ref->decl.module, ref->decl.node);
}

static MsSymbolId declared_symbol(const Builder *b, uint32_t module, const MsDecl *decl) {
  MsName name = 0;
  if (!ms_decl_name(decl, &name)) {
    return 0;
  }
  const MsSymbolId *found = ms_scope_get(&b->program->modules.ptr[module].scope, name);
  return found != NULL && b->program->symbols.ptr[*found].decl == decl ? *found : 0;
}

/* The user interface operation `entry` supplies, or 0 with `*interface` unset. A type satisfies an interface by having
 * its operations with the exact signature, so such a method shares the operation's identity: renaming one renames the
 * interface and every type that meets it. */
static bool supplied_operation(const Builder *b, const MsMethodEntry *entry, MsSymbolId *interface) {
  MsCheckProgram *program = b->program;
  const MsTyTable *types = &program->types;
  for (uint32_t module = 0; module < program->user_modules; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t at = 0; at < tree->ndecls; at++) {
      const MsSymbolId id = tree->decls[at]->kind == MS_D_INTERFACE ? declared_symbol(b, module, tree->decls[at]) : 0;
      const MsSymbol *symbol = &program->symbols.ptr[id];
      const MsDef *def = id == 0 || symbol->ty == MS_TY_NONE || symbol->def == 0 ? NULL : ms_defs_get(&program->defs, symbol->def);
      for (size_t op = 0; def != NULL && op < def->operations.len; op++) {
        const MsOperation *operation = &def->operations.ptr[op];
        const size_t count = ms_ty_param_count(types, entry->ty);
        if (operation->name != entry->name || entry->ty != operation->ty || ms_ty_param_count(types, operation->ty) != count ||
            ms_check_operation_type(program, symbol->ty, operation, entry->receiver) != entry->ty) {
          continue;
        }
        bool same = true;
        for (size_t index = 0; index < count; index++) {
          same = same && ms_ty_params(types, entry->ty)[index].name == ms_ty_params(types, operation->ty)[index].name;
        }
        if (same) {
          *interface = id;
          return true;
        }
      }
    }
  }
  return false;
}

static MsIdentity method_id(Builder *b, const MsMethodEntry *entry) {
  MsIdentity *known = &b->methods[entry - b->program->methods.ptr];
  if (known->kind == MS_ID_NONE) {
    const MsTyKind kind = ms_ty_kind(&b->program->types, entry->receiver);
    MsSymbolId interface = 0;
    *known = (kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE) && supplied_operation(b, entry, &interface)
                 ? operation_id(b, interface, entry->name)
                 : (MsIdentity){.kind = MS_ID_METHOD, .file = module_file(b, entry->module), .offset = entry->source->pos.offset};
  }
  return *known;
}

/* The type a parameter or field was written with: its checked fact, else the type its annotation resolved to. */
static MsTy written_type(const Builder *b, uint32_t module, const MsParam *param) {
  const MsTy ty = ms_facts_type(&b->program->modules.ptr[module].facts, param->id);
  const uint32_t at = ty == MS_TY_NONE && param->ty != NULL && module < b->program->user_modules ? b->type_at[module][param->ty->id] : 0;
  return at != 0 ? b->program->type_refs.ptr[at - 1].ty : ty;
}

/* The identity of the binding a ref names: a parameter or field of the declaration being walked, else a local. */
static MsIdentity binding_id(const Builder *b, const MsRef *ref) {
  for (uint32_t index = 0; ref->kind == MS_REF_PARAM && b->param_owner.kind != MS_ID_NONE && index < b->params.len; index++) {
    if (b->params.ptr[index]->id != ref->decl.node) {
      continue;
    }
    MsIdentity id = b->param_owner;
    if (id.kind == MS_ID_FIELD) {
      id.name = b->params.ptr[index]->name;
    } else {
      id.index = index;
    }
    return id;
  }
  return (MsIdentity){.kind = MS_ID_BINDING, .file = module_file(b, ref->decl.module), .offset = ref->decl.node, .index = ref->local};
}

static bool namespace_identity(const Builder *b, uint32_t module, MsName local, MsIdentity *out) {
  const MsModuleInfo *info = &b->program->modules.ptr[module];
  const MsSymbolId *slot = ms_scope_get(&info->namespaces, local);
  if (slot == NULL || *slot == 0) return false;
  const MsModule *tree = info->tree;
  for (uint32_t i = 0; i < tree->nimports; i++) {
    const MsImport *imp = &tree->imports[i];
    if (imp->is_namespace && imp->local == local) {
      *out = (MsIdentity){.kind = MS_ID_NAMESPACE, .file = module_file(b, module), .offset = imp->local_pos.offset, .index = *slot - 1u};
      return true;
    }
  }
  return false;
}

/* ---- module-level declarations ---- */

static void declare_symbols(Builder *b, uint32_t module) {
  const MsModuleInfo *info = &b->program->modules.ptr[module];
  const MsModule *tree = info->tree;
  for (uint32_t at = 0; at < tree->ndecls; at++) {
    const MsDecl *decl = tree->decls[at];
    const MsSymbolId id = declared_symbol(b, module, decl);
    if (id == 0) {
      continue;
    }
    const MsSymbol *symbol = &b->program->symbols.ptr[id];
    const MsTy value = decl->kind == MS_D_CONST && symbol->ty == MS_TY_NONE ? ms_facts_type(&info->facts, decl->u.konst.value->id) : symbol->ty;
    add(b, symbol_id(b, id), symbol->name, module, decl->name_pos.offset, true, false, value, id);
    if (symbol->ty == MS_TY_NONE || symbol->def == 0) {
      continue;
    }
    const MsDef *def = ms_defs_get(&b->program->defs, symbol->def);
    for (uint32_t index = 0; decl->kind == MS_D_TYPE && index < decl->u.type.fields.len; index++) {
      const MsParam *field = decl->u.type.fields.ptr[index];
      for (size_t slot = 0; slot < def->fields.len; slot++) {
        if (def->fields.ptr[slot].name == field->name) {
          add(b, member_id(b, MS_ID_FIELD, id, field->name, 0), field->name, module, field->pos.offset, true, false, def->fields.ptr[slot].ty, 0);
        }
      }
    }
    for (uint32_t index = 0; decl->kind == MS_D_ENUM && index < decl->u.enumeration.cases.len; index++) {
      const MsCase *kase = decl->u.enumeration.cases.ptr[index];
      add(b, member_id(b, MS_ID_CASE, id, kase->name, 0), kase->name, module, kase->pos.offset, true, false, symbol->ty, 0);
      for (uint32_t member = 0; member < kase->fields.len; member++) {
        const MsParam *field = kase->fields.ptr[member];
        add(b, member_id(b, MS_ID_CASE, id, kase->name, field->name), field->name, module, field->pos.offset, true, false,
            written_type(b, module, field), 0);
      }
    }
    for (uint32_t index = 0; decl->kind == MS_D_INTERFACE && index < decl->u.iface.methods.len; index++) {
      const MsMethod *method = decl->u.iface.methods.ptr[index];
      for (size_t op = 0; op < def->operations.len; op++) {
        if (def->operations.ptr[op].name == method->func.name) {
          add(b, operation_id(b, id, method->func.name), method->func.name, module, method->pos.offset, true, false,
              ms_ty_replace(&b->program->types, def->operations.ptr[op].ty, symbol->ty, resolver_primitive(b->program, MS_BUILTIN_SelfType)), 0);
        }
      }
    }
  }
  for (uint32_t index = 0; index < tree->nimports; index++) {
    const MsImport *import = &tree->imports[index];
    if (import->is_namespace) {
      MsIdentity ns_id = {0};
      if (namespace_identity(b, module, import->local, &ns_id)) {
        add(b, ns_id, import->local, module, import->local_pos.offset, true, false, MS_TY_NONE, 0);
      }
      continue;
    }
    const MsSymbolId *found = ms_scope_get(&info->imports, import->local);
    if (found == NULL || *found == 0) {
      continue;
    }
    /* `import sin as libm_sin`: the name the module exports is a mention of the same symbol. */
    const MsTy ty = b->program->symbols.ptr[*found].ty;
    add(b, symbol_id(b, *found), import->local, module, import->local_pos.offset, false, false, ty, *found);
    add(b, symbol_id(b, *found), import->name, module, import->name_pos.offset, false, false, ty, *found);
  }
}

/* ---- parameters and locals ---- */

static void declare_pattern(Builder *b, const MsPattern *pattern) {
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  const MsRef *ref = ms_facts_ref(facts, pattern->id);
  if (pattern->kind == MS_P_NAME && ref != NULL && ref->kind == MS_REF_LOCAL) {
    add(b, binding_id(b, ref), pattern->u.name, b->module, pattern->pos.offset, true, false, ms_facts_type(facts, pattern->id), 0);
  } else if (pattern->kind == MS_P_LIST) {
    for (uint32_t index = 0; index < pattern->u.list.len; index++) {
      declare_pattern(b, pattern->u.list.ptr[index]);
    }
  } else if (pattern->kind == MS_P_TYPE) {
    const MsTy record = ms_facts_type(facts, pattern->id);
    const MsSymbolId parent = ms_ty_kind(&b->program->types, record) == MS_TY_TYPE ? type_symbol(b, record) : 0;
    const MsSymbol *owner = parent != 0 ? &b->program->symbols.ptr[parent] : NULL;
    const MsDef *def = owner != NULL && owner->def != 0 ? ms_defs_get(&b->program->defs, owner->def) : NULL;
    for (uint32_t index = 0; index < pattern->u.fields.len; index++) {
      const MsPatternField *field = &pattern->u.fields.ptr[index];
      for (size_t slot = 0; def != NULL && slot < def->fields.len; slot++) {
        if (def->fields.ptr[slot].name == field->name) {
          add(b, member_id(b, MS_ID_FIELD, parent, field->name, 0), field->name, b->module, field->pos.offset, false, false,
              def->fields.ptr[slot].ty, 0);
        }
      }
      declare_pattern(b, field->pattern);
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

/* The parameters a function declares. A function with no body (an extern or a stub) is never walked, so its parameters
 * have no checked facts: they take the type of the function's signature instead. */
static void declare_parameters(Builder *b, MsParams params, MsTy signature) {
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  const MsTyTable *types = &b->program->types;
  const bool listed = signature != MS_TY_NONE && ms_ty_kind(types, signature) == MS_TY_FUNCTION && ms_ty_param_count(types, signature) == params.len;
  for (uint32_t index = 0; index < params.len; index++) {
    const MsParam *param = params.ptr[index];
    const MsRef ref = {.kind = MS_REF_PARAM, .decl = {b->module, param->id}};
    MsTy ty = ms_facts_type(facts, param->id);
    if (ty == MS_TY_NONE && listed) ty = ms_ty_params(types, signature)[index].ty;
    if (ty == MS_TY_NONE) ty = written_type(b, b->module, param); /* an operation of an interface */
    add(b, binding_id(b, &ref), param->name, b->module, param->pos.offset, true, false, ty, 0);
  }
}

/* ---- uses ---- */

static void use_name(Builder *b, const MsExpr *expr, const MsRef *ref, MsTy ty, bool write) {
  const MsName name = expr->u.sym;
  if (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM) {
    add(b, binding_id(b, ref), name, b->module, expr->pos.offset, false, write, ty, 0);
    return;
  }
  if (ref->kind == MS_REF_CASE) {
    const MsSymbolId parent = type_symbol(b, ref->owner);
    if (parent != 0 && b->program->symbols.ptr[parent].module >= b->program->user_modules) {
      add(b, (MsIdentity){.kind = MS_ID_NATIVE, .name = name}, name, b->module, expr->pos.offset, false, write, ty, 0);
    } else if (parent != 0) {
      add(b, member_id(b, MS_ID_CASE, parent, name, 0), name, b->module, expr->pos.offset, false, false, ref->owner, 0);
    }
    return;
  }
  if (ref->kind == MS_REF_MODULE) {
    MsIdentity ns_id = {0};
    if (namespace_identity(b, b->module, name, &ns_id)) {
      add(b, ns_id, name, b->module, expr->pos.offset, false, false, MS_TY_NONE, 0);
    }
    return;
  }
  const MsSymbolId symbol = symbol_of_ref(b, ref);
  if (symbol != 0 && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_CONSTANT || ref->kind == MS_REF_TYPE || ref->kind == MS_REF_NATIVE)) {
    /* A generic function written with type arguments (`f[Int]`) has no type of its own at the name: the application has. */
    add(b, symbol_id(b, symbol), name, b->module, expr->pos.offset, false, write, ty != MS_TY_NONE ? ty : b->program->symbols.ptr[symbol].ty, symbol);
  }
}

/* The operation a native method is: the interface of the standard module whose method node the ref names. */
static MsIdentity native_operation_id(const Builder *b, const MsRef *ref, MsName name) {
  const MsModuleInfo *info = &b->program->modules.ptr[ref->decl.module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsDecl *decl = b->program->symbols.ptr[id].decl;
    for (uint32_t at = 0; decl != NULL && decl->kind == MS_D_INTERFACE && at < decl->u.iface.methods.len; at++) {
      if (decl->u.iface.methods.ptr[at]->id == ref->decl.node) {
        return operation_id(b, id, name);
      }
    }
  }
  return (MsIdentity){0};
}

static void use_member(Builder *b, const MsExpr *expr, const MsRef *ref, MsTy ty, bool write) {
  const MsName name = expr->u.member.name;
  const MsTyTable *types = &b->program->types;
  if (ref->kind == MS_REF_FIELD) {
    MsTy receiver = ms_facts_type(&b->program->modules.ptr[b->module].facts, expr->u.member.left->id);
    /* A value narrowed by `!= null` keeps its optional type in the facts; the field belongs to the payload. */
    if (ms_ty_is(types, receiver, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, receiver) == 1) {
      receiver = ms_ty_args(types, receiver)[0];
    }
    const MsSymbolId parent = ms_ty_kind(types, receiver) == MS_TY_TYPE ? type_symbol(b, receiver) : 0;
    if (parent != 0) {
      add(b, member_id(b, MS_ID_FIELD, parent, name, 0), name, b->module, expr->pos.offset, false, write, ty, 0);
    }
  } else if (ref->kind == MS_REF_CASE) {
    const MsSymbolId parent = type_symbol(b, ref->owner);
    if (parent != 0) {
      add(b, member_id(b, MS_ID_CASE, parent, name, 0), name, b->module, expr->pos.offset, false, false, ty, 0);
    }
  } else if (ref->kind == MS_REF_METHOD || ref->kind == MS_REF_OPERATION) {
    const MsMethodEntry *entry = ref->kind == MS_REF_OPERATION ? NULL : ms_check_method_at(b->program, ref->decl.module, ref->decl.node);
    add(b, entry != NULL ? method_id(b, entry) : native_operation_id(b, ref, name), name, b->module, expr->pos.offset, false, write, ty, 0);
  } else if (ref->kind == MS_REF_NATIVE) {
    const MsMethodEntry *entry = ms_check_method_at(b->program, ref->decl.module, ref->decl.node);
    const MsSymbolId symbol = entry == NULL ? symbol_of_ref(b, ref) : 0;
    if (entry != NULL) {
      add(b, method_id(b, entry), name, b->module, expr->pos.offset, false, write, ty, 0);
    } else if (symbol != 0) {
      add(b, symbol_id(b, symbol), name, b->module, expr->pos.offset, false, write, ty != MS_TY_NONE ? ty : b->program->symbols.ptr[symbol].ty, symbol);
    } else {
      add(b, native_operation_id(b, ref, name), name, b->module, expr->pos.offset, false, write, ty, 0);
    }
  } else {
    const MsSymbolId symbol = symbol_of_ref(b, ref);
    if (symbol != 0 && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_CONSTANT || ref->kind == MS_REF_TYPE)) {
      add(b, symbol_id(b, symbol), name, b->module, expr->pos.offset, false, write, ty != MS_TY_NONE ? ty : b->program->symbols.ptr[symbol].ty, symbol);
    }
  }
}

static const MsExpr *peel_apply(const MsExpr *expr) {
  while (expr->kind == MS_E_APPLY) {
    expr = expr->u.apply.left;
  }
  return expr;
}

/* The constructor a call builds: its case, its type, and the labels of its arguments. */
static void use_call(Builder *b, const MsExpr *expr, const MsCall *call, MsTy ty) {
  const MsTyTable *types = &b->program->types;
  const MsExpr *callee = expr->u.call.callee;
  const MsExpr *written = peel_apply(callee);
  const uint32_t at = written->pos.offset;
  if (callee->kind == MS_E_APPLY && callee->u.apply.left->kind == MS_E_MEMBER &&
      (call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_NATIVE || call->callee.kind == MS_REF_OPERATION)) {
    use_member(b, callee->u.apply.left, &call->callee, call->callee_ty, false);
  }
  if (call->callee.kind == MS_REF_CASE) {
    const MsSymbolId parent = type_symbol(b, call->callee.owner);
    const bool member = written->kind == MS_E_MEMBER;
    if (parent == 0 || (!member && written->kind != MS_E_NAME)) {
      return;
    }
    const MsName case_name = member ? written->u.member.name : written->u.sym;
    add(b, member_id(b, MS_ID_CASE, parent, case_name, 0), case_name, b->module, at, false, false, ty, 0);
    if (!member) {
      /* A constructor named bare (`ok`, `Node`) is also a name of its own: the standard one's native, a project one's enum. */
      const bool user = b->program->symbols.ptr[parent].module < b->program->user_modules;
      add(b, user ? symbol_id(b, parent) : (MsIdentity){.kind = MS_ID_NATIVE, .name = case_name}, case_name, b->module, at, false, false, ty,
          user ? parent : 0);
    }
    const MsExpr *root = member ? peel_apply(written->u.member.left) : NULL;
    if (root != NULL && root->kind == MS_E_NAME) {
      add(b, symbol_id(b, parent), root->u.sym, b->module, root->pos.offset, false, false, ty, parent);
    }
    /* The labels of a constructor call (`Shape.Circle(radius: 3)`) name fields of the case. */
    const MsSymbol *owner = &b->program->symbols.ptr[parent];
    const MsDef *def = owner->def == 0 ? NULL : ms_defs_get(&b->program->defs, owner->def);
    for (size_t c = 0; def != NULL && c < def->cases.len; c++) {
      for (uint32_t index = 0; def->cases.ptr[c].name == case_name && index < expr->u.call.args.len; index++) {
        const MsArg *arg = &expr->u.call.args.ptr[index];
        for (size_t slot = 0; arg->has_name && slot < def->cases.ptr[c].fields.len; slot++) {
          if (def->cases.ptr[c].fields.ptr[slot].name == arg->name) {
            add(b, member_id(b, MS_ID_CASE, parent, case_name, arg->name), arg->name, b->module, arg->pos.offset, false, false,
                def->cases.ptr[c].fields.ptr[slot].ty, 0);
          }
        }
      }
    }
    return;
  }
  if (call->callee.kind == MS_REF_TYPE) {
    MsSymbolId parent = symbol_of_ref(b, &call->callee);
    parent = parent != 0 ? parent : type_symbol(b, ty); /* a native type has no declaration node */
    const MsDef *def = parent == 0 || b->program->symbols.ptr[parent].def == 0 ? NULL : ms_defs_get(&b->program->defs, b->program->symbols.ptr[parent].def);
    if (written->kind == MS_E_NAME && parent != 0) {
      add(b, symbol_id(b, parent), written->u.sym, b->module, at, false, false, ty, parent);
    }
    for (uint32_t index = 0; def != NULL && index < expr->u.call.args.len; index++) {
      const MsArg *arg = &expr->u.call.args.ptr[index];
      if (!arg->has_name) {
        continue;
      }
      const MsIdentity field = member_id(b, MS_ID_FIELD, parent, arg->name, 0);
      bool matched = false;
      for (size_t slot = 0; slot < def->fields.len; slot++) {
        if (def->fields.ptr[slot].name == arg->name) {
          matched = true;
          const size_t count = ms_ty_arg_count(types, ty) < def->variables.len ? ms_ty_arg_count(types, ty) : def->variables.len;
          add(b, field, arg->name, b->module, arg->pos.offset, false, false,
              ms_ty_subst(&b->program->types, def->fields.ptr[slot].ty, def->variables.ptr, ms_ty_args(types, ty), count), 0);
        }
      }
      if (!matched) {
        /* A native or synthetic constructor parameter (`List(reserve: n)`, `Bytes(values: [1])`) has the type of what it labels. */
        add(b, field, arg->name, b->module, arg->pos.offset, false, false,
            ms_facts_type(&b->program->modules.ptr[b->module].facts, arg->value->id), 0);
      }
    }
    return;
  }
  /* `Array[T, N](fill: v)` and `Simd[T, N](fill: v)` build a value of a type with no declaration: the label has the type of what it labels. */
  const bool filled = call->constructor && (ms_ty_is(types, ty, MS_BUILTIN_Simd) || ms_ty_is(types, ty, MS_BUILTIN_Array));
  for (uint32_t index = 0; filled && index < expr->u.call.args.len; index++) {
    const MsArg *arg = &expr->u.call.args.ptr[index];
    if (arg->has_name) {
      add(b, member_id(b, MS_ID_FIELD, 0, arg->name, 0), arg->name, b->module, arg->pos.offset, false, false,
          ms_facts_type(&b->program->modules.ptr[b->module].facts, arg->value->id), 0);
    }
  }
  /* A prelude constructor (`ok`, `error`, `some`) builds a case of the type it returns. */
  const MsSymbolId parent = call->constructor ? type_symbol(b, ty) : 0;
  if (parent != 0 && written->kind == MS_E_NAME) {
    add(b, member_id(b, MS_ID_CASE, parent, written->u.sym, 0), written->u.sym, b->module, at, false, false, ty, 0);
  }
}

/* A match path names a case of the scrutinee's alternative, or over an interface value the type it tests for. It
 * bypasses expression inference, so both come from the scrutinee's type and the module's scope. */
static void match_path(Builder *b, MsTy ty, const MsExpr *path, bool test_type) {
  const MsModuleInfo *info = &b->program->modules.ptr[b->module];
  const MsTyKind kind = ty == MS_TY_NONE ? MS_TY_INVALID : ms_ty_kind(&b->program->types, ty);
  const MsExpr *named = path->kind == MS_E_MEMBER ? peel_apply(path->u.member.left) : peel_apply(path);
  if (named->kind != MS_E_NAME) {
    return;
  }
  const MsSymbolId *scoped = ms_scope_get(&info->scope, named->u.sym);
  scoped = scoped != NULL ? scoped : ms_scope_get(&info->imports, named->u.sym);
  if (kind == MS_TY_CONTRACT && test_type && (path->kind == MS_E_NAME || path->kind == MS_E_APPLY)) {
    if (scoped != NULL && *scoped != 0 && b->program->symbols.ptr[*scoped].kind == MS_SYMBOL_TYPE) {
      add(b, symbol_id(b, *scoped), named->u.sym, b->module, named->pos.offset, false, false, b->program->symbols.ptr[*scoped].ty, *scoped);
    }
    return;
  }
  const MsSymbolId parent = kind == MS_TY_ALTERNATIVE ? type_symbol(b, ty) : 0;
  if (parent == 0) {
    return;
  }
  MsName name = path->kind == MS_E_NAME ? path->u.sym : path->u.member.name;
  if (path->kind == MS_E_MEMBER) {
    const MsRef *ref = ms_facts_ref(&info->facts, named->id);
    const MsSymbolId qualifier = ref != NULL && ref->kind != MS_REF_NONE ? symbol_of_ref(b, ref) : scoped != NULL ? *scoped : 0;
    if (qualifier != parent) {
      return;
    }
    add(b, symbol_id(b, parent), named->u.sym, b->module, named->pos.offset, false, false, ty, parent);
  }
  const MsDef *def = ms_defs_get(&b->program->defs, b->program->symbols.ptr[parent].def);
  for (size_t index = 0; index < def->cases.len; index++) {
    if (def->cases.ptr[index].name == name) {
      add(b, member_id(b, MS_ID_CASE, parent, name, 0), name, b->module, path->pos.offset, false, false, ty, 0);
      return;
    }
  }
}

/* Argument labels resolve to the parameters of a callee with a body, whichever module declares it. */
static void use_labels(Builder *b, const MsExpr *expr, const MsCall *call) {
  const bool function = call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_NATIVE; /* an extern is a native */
  const uint32_t home = call->callee.decl.module;
  if ((!function && call->callee.kind != MS_REF_METHOD) || call->callee.decl.node == 0) {
    return;
  }
  const MsSymbolId callee = symbol_of_ref(b, &call->callee);
  const MsDecl *decl = function && callee != 0 ? b->program->symbols.ptr[callee].decl : NULL;
  const MsMethodEntry *entry = function ? NULL : ms_check_method_at(b->program, home, call->callee.decl.node);
  if (function ? decl == NULL || decl->kind != MS_D_FN || decl->id != call->callee.decl.node : entry == NULL) {
    return;
  }
  const MsParams params = function ? decl->u.fn.params : entry->source->func.params;
  const MsTyTable *types = &b->program->types;
  const MsTy signature = callee != 0 ? b->program->symbols.ptr[callee].ty : MS_TY_NONE;
  const bool listed = signature != MS_TY_NONE && ms_ty_kind(types, signature) == MS_TY_FUNCTION && ms_ty_param_count(types, signature) == params.len;
  for (uint32_t index = 0; index < expr->u.call.args.len; index++) {
    const MsArg *arg = &expr->u.call.args.ptr[index];
    for (uint32_t at = 0; arg->has_name && at < params.len; at++) {
      if (params.ptr[at]->name != arg->name) {
        continue;
      }
      MsTy label = written_type(b, home, params.ptr[at]); /* an extern has no body to check */
      if (label == MS_TY_NONE && listed) label = ms_ty_params(types, signature)[at].ty;
      add(b, (MsIdentity){.kind = MS_ID_PARAMETER, .file = module_file(b, home), .offset = function ? decl->pos.offset : entry->source->pos.offset, .index = at},
          arg->name, b->module, arg->pos.offset, false, false, label, 0);
    }
  }
}

static void walk_expr(void *context, const MsExpr *expr) {
  Builder *b = context;
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  const MsTyTable *types = &b->program->types;
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  const MsTy ty = ms_facts_type(facts, expr->id);
  const bool write = expr == b->target;
  if (expr->kind == MS_E_NAME && ref != NULL) {
    use_name(b, expr, ref, ty, write);
  } else if (expr->kind == MS_E_NAME) {
    MsIdentity ns_id = {0};
    if (namespace_identity(b, b->module, expr->u.sym, &ns_id)) {
      add(b, ns_id, expr->u.sym, b->module, expr->pos.offset, false, false, MS_TY_NONE, 0);
    }
  } else if (expr->kind == MS_E_MEMBER && ref != NULL) {
    use_member(b, expr, ref, ty, write);
  } else if (expr->kind == MS_E_CALL && ms_facts_call(facts, expr->id) != NULL) {
    use_call(b, expr, ms_facts_call(facts, expr->id), ty);
    use_labels(b, expr, ms_facts_call(facts, expr->id));
  } else if (expr->kind == MS_E_LAMBDA) {
    for (uint32_t index = 0; index < expr->u.lambda.params.len; index++) {
      const MsParam *param = expr->u.lambda.params.ptr[index];
      const MsRef local = {.kind = MS_REF_PARAM, .decl = {b->module, param->id}};
      add(b, binding_id(b, &local), param->name, b->module, param->pos.offset, true, false, ms_facts_type(facts, param->id), 0);
    }
  }
  for (uint32_t index = 0; expr->kind == MS_E_MATCH && index < expr->u.match.arms.len; index++) {
    const MsArm *arm = expr->u.match.arms.ptr[index];
    const MsTy scrutinee = ms_facts_type(facts, expr->u.match.scrutinee->id);
    const bool optional = ms_ty_is(types, scrutinee, MS_BUILTIN_Nullable) && ms_ty_arg_count(types, scrutinee) == 1;
    const uint32_t npats = ms_arm_pat_count(arm);
    for (uint32_t pi = 0; pi < npats; pi++) {
      const MsArmPat pat = ms_arm_pat_at(arm, pi);
      const MsRef *pat_ref = ms_facts_ref(facts, pat.id);
      for (uint32_t at = 0; pat_ref != NULL && at < pat.bindings.len; at++) {
        const MsArmBinding *bound = &pat.bindings.ptr[at];
        const MsRef *bref = ms_facts_ref(facts, bound->id);
        const uint32_t loc_id = bref != NULL && bref->kind == MS_REF_LOCAL ? bref->local : pat_ref->local + at;
        const MsRef local = {.kind = MS_REF_LOCAL, .decl = {b->module, bound->id}, .local = loc_id};
        if (!ms_span_is_text(ms_names_span(b->program->names, bound->name), "_")) {
          add(b, binding_id(b, &local), bound->name, b->module, bound->pos.offset, pi == 0, false, record_type(b, bound->name, pat.pos.offset), 0);
        }
      }
      if ((optional || !arm->from_if) && pat.range_end == NULL) {
        match_path(b, optional ? ms_ty_args(types, scrutinee)[0] : scrutinee, pat.path, !optional);
      }
    }
  }
}

static void walk_stmt(void *context, const MsStmt *stmt) {
  Builder *b = context;
  const MsFacts *facts = &b->program->modules.ptr[b->module].facts;
  const MsRef *ref = ms_facts_ref(facts, stmt->id);
  if (stmt->kind == MS_S_BIND) {
    declare_pattern(b, stmt->u.bind.pattern);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL) {
    declare_pattern(b, stmt->u.branch.binding);
  } else if (stmt->kind == MS_S_FOR && ref != NULL && ref->kind == MS_REF_LOCAL) {
    add(b, binding_id(b, ref), stmt->u.each.name, b->module, stmt->u.each.name_pos.offset, true, false, ms_facts_type(facts, stmt->id), 0);
  } else if (stmt->kind == MS_S_ASSIGN && stmt->u.assign.target != NULL) {
    b->target = stmt->u.assign.target;
  } else if (stmt->kind == MS_S_ASSIGN && ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_PARAM)) {
    add(b, binding_id(b, ref), stmt->u.assign.name, b->module, stmt->pos.offset, false, true, ms_facts_type(facts, stmt->id), 0);
  }
}

/* Walks one callable: its parameters are declared, and its body names them. */
static void walk_callable(Builder *b, const MsVisitor *visitor, const MsFunc *func, uint32_t declared_at, MsTy signature) {
  b->params = func->params;
  b->param_owner = (MsIdentity){.kind = MS_ID_PARAMETER, .file = module_file(b, b->module), .offset = declared_at};
  declare_parameters(b, func->params, signature);
  ms_walk_callable(visitor, func->params, func->body);
}

static void walk_module(Builder *b, uint32_t module) {
  b->module = module;
  const MsModuleInfo *info = &b->program->modules.ptr[module];
  const MsVisitor visitor = {.ctx = b, .stmt = walk_stmt, .expr = walk_expr};
  for (uint32_t at = 0; at < info->tree->ndecls; at++) {
    const MsDecl *decl = info->tree->decls[at];
    const bool iface = decl->kind == MS_D_INTERFACE;
    b->params = (MsParams){0};
    b->param_owner = (MsIdentity){0};
    if (decl->kind == MS_D_FN) {
      const MsSymbolId *symbol = ms_scope_get(&info->scope, decl->u.fn.name);
      walk_callable(b, &visitor, &decl->u.fn, decl->pos.offset, symbol != NULL ? b->program->symbols.ptr[*symbol].ty : MS_TY_NONE);
      continue;
    }
    for (uint32_t index = 0; (iface || decl->kind == MS_D_IMPL) && index < (iface ? decl->u.iface.methods.len : decl->u.impl.methods.len); index++) {
      const MsMethod *method = iface ? decl->u.iface.methods.ptr[index] : decl->u.impl.methods.ptr[index];
      walk_callable(b, &visitor, &method->func, method->pos.offset, MS_TY_NONE);
    }
    if (decl->kind == MS_D_TYPE && declared_symbol(b, module, decl) != 0) {
      b->params = decl->u.type.fields;
      b->param_owner = member_id(b, MS_ID_FIELD, declared_symbol(b, module, decl), 0, 0);
    }
    if (!iface && decl->kind != MS_D_IMPL) {
      ms_walk_decl(&visitor, decl);
    }
  }
}

static void declare_methods(Builder *b) {
  for (size_t index = 0; index < b->program->methods.len; index++) {
    const MsMethodEntry *entry = &b->program->methods.ptr[index];
    if (entry->module < b->program->user_modules) {
      add(b, method_id(b, entry), entry->source->func.name, entry->module, entry->source->pos.offset, true, false, entry->ty, 0);
    }
  }
}

/* ---- written types and type parameters ---- */

MS_MAP_DEFINE(SiteTypes, site_types, uint64_t, MsTy, ms_hash_u64_key, ms_equal_u64_key)

static MsIdentity type_parameter_id(const Builder *b, uint32_t module, uint32_t offset) {
  return (MsIdentity){.kind = MS_ID_TYPE_PARAMETER, .file = module_file(b, module), .offset = offset};
}

/* A type parameter's declaration. It has the type of its first use, or its declared variable when unused. */
static void declare_type_parameters(Builder *b, uint32_t module, MsTypeParams params, const SiteTypes *used, const MsTy *vars, size_t var_count) {
  for (uint32_t index = 0; index < params.len; index++) {
    const uint32_t offset = params.ptr[index]->pos.offset;
    const MsTy *seen = site_types_get(used, (uint64_t)module << 32 | offset);
    MsTy ty = seen != NULL ? *seen : MS_TY_NONE;
    for (size_t k = 0; ty == MS_TY_NONE && k < var_count; k++) {
      const MsTyVariable *v = ms_ty_variable(&b->program->types, vars[k]);
      if (v != NULL && v->module == module && v->offset == offset) ty = vars[k];
    }
    if (ty == MS_TY_NONE && index < var_count) ty = vars[index];
    add(b, type_parameter_id(b, module, offset), params.ptr[index]->name, module, offset, true, false, ty, 0);
  }
}

/* The checker recorded every written type as it resolved it: a name that resolved to a nominal type or an alias is an
 * occurrence of its symbol, and one that resolved to a type variable is an occurrence of the parameter that declares
 * the variable, so both navigate without resolving a scope again here. */
static void type_sites(Builder *b, MsWrittenTypes *written) {
  MsCheckProgram *program = b->program;
  SiteTypes used = {0};
  for (size_t index = 0; index < program->type_refs.len; index++) {
    const MsTypeRefRecord *site = &program->type_refs.ptr[index];
    if (b->type_at[site->module][site->node] != index + 1) {
      continue; /* the signature pass resolved it first, in scope of its variables */
    }
    if (site->offset == 0) {
      continue; /* restored from the module cache, which keeps no positions; no type is written at byte 0 */
    }
    if (written != NULL && site->ty != MS_TY_NONE) {
      ms_written_types_push(b->arena, written, (MsWrittenType){.module = site->module, .offset = site->offset, .ty = site->ty});
    }
    if (site->name == MS_NAME_EMPTY) {
      continue;
    }
    const MsTyVariable *variable = site->ty == MS_TY_NONE ? NULL : ms_ty_variable(&program->types, site->ty);
    if (variable != NULL && variable->offset != 0 && ms_ty_row(&program->types, site->ty)->name == site->name) {
      const uint64_t key = (uint64_t)variable->module << 32 | variable->offset;
      if (site_types_get(&used, key) == NULL) {
        site_types_put(&used, key, site->ty);
      }
      add(b, type_parameter_id(b, variable->module, variable->offset), site->name, site->module, site->offset, false, false, site->ty, 0);
    }
    /* A type alias to a type set or primitive (`type CChar = Int8`) has no nominal type: the alias declares it. */
    MsSymbolId symbol = type_symbol(b, site->ty);
    symbol = symbol != 0 ? symbol : site->alias;
    symbol = symbol != 0 ? symbol : builtin_symbol(b, site->ty, site->name);
    /* `Self` in an interface is the contract's marker, not a mention of the interface. */
    const MsDecl *decl = b->program->symbols.ptr[symbol].decl;
    const MsSpan site_text = ms_names_span(program->names, site->name);
    size_t dot = 0;
    if (symbol != 0 && ms_span_find_byte(site_text, '.', &dot) && dot > 0 && dot + 1 < site_text.len) {
      const MsName ns_name = ms_names_intern(program->names, ms_span_of(site_text.ptr, dot));
      const MsName member_name = ms_names_intern(program->names, ms_span_of(site_text.ptr + dot + 1, site_text.len - dot - 1));
      MsIdentity ns_id = {0};
      if (namespace_identity(b, site->module, ns_name, &ns_id)) {
        add(b, ns_id, ns_name, site->module, site->offset, false, false, MS_TY_NONE, 0);
      }
      add(b, symbol_id(b, symbol), member_name, site->module, site->offset + (uint32_t)dot + 1u, false, false, site->ty, symbol);
    } else if (symbol != 0 && !(decl != NULL && decl->kind == MS_D_INTERFACE && ms_span_is_text(site_text, "Self"))) {
      add(b, symbol_id(b, symbol), site->name, site->module, site->offset, false, false, site->ty, symbol);
    }
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t at = 0; at < tree->ndecls; at++) {
      const MsDecl *decl = tree->decls[at];
      const bool iface = decl->kind == MS_D_INTERFACE;
      const MsSymbolId sid = ms_check_decl_symbol(program, module, decl->id);
      const MsSymbol *sym = sid != 0 ? &program->symbols.ptr[sid] : NULL;
      const MsDef *def = sym != NULL && sym->def != 0 ? ms_defs_get(&program->defs, sym->def) : NULL;
      const MsTy *dvars = sym != NULL && sym->var_count > 0 ? program->symbol_vars.ptr + sym->var_at : (def != NULL ? def->variables.ptr : NULL);
      const size_t dvar_count = sym != NULL && sym->var_count > 0 ? sym->var_count : (def != NULL ? def->variables.len : 0);
      declare_type_parameters(b, module, ms_check_decl_type_params(decl), &used, dvars, dvar_count);
      for (uint32_t index = 0; (iface || decl->kind == MS_D_IMPL) && index < (iface ? decl->u.iface.methods.len : decl->u.impl.methods.len); index++) {
        const MsMethod *m = iface ? decl->u.iface.methods.ptr[index] : decl->u.impl.methods.ptr[index];
        const MsTy *mvars = NULL;
        size_t mvar_count = 0;
        if (iface && def != NULL && index < def->operations.len) {
          mvars = def->operations.ptr[index].variables.ptr;
          mvar_count = def->operations.ptr[index].variables.len;
        } else if (!iface) {
          const MsMethodEntry *me = ms_check_method_at(program, module, m->id);
          if (me != NULL) { mvars = me->variables.ptr; mvar_count = me->variables.len; }
        }
        declare_type_parameters(b, module, m->func.type_params, &used, mvars, mvar_count);
      }
    }
  }
  site_types_free(&used);
}

/* ---- the index ---- */

static int64_t compare_names(const MsNames *names, MsName a, const MsNames *other, MsName b) {
  return names == other && a == b ? 0 : ms_span_compare(ms_names_span(names, a), ms_names_span(other, b));
}

static int64_t compare_identity(const MsNames *names, const MsIdentity *a, const MsNames *other, const MsIdentity *b) {
  int64_t order = (int64_t)a->kind - (int64_t)b->kind;
  order = order != 0 ? order : compare_names(names, a->file, other, b->file);
  order = order != 0 ? order : (int64_t)a->offset - (int64_t)b->offset;
  order = order != 0 ? order : compare_names(names, a->owner, other, b->owner);
  order = order != 0 ? order : compare_names(names, a->name, other, b->name);
  order = order != 0 ? order : compare_names(names, a->sub, other, b->sub);
  return order != 0 ? order : (int64_t)a->index - (int64_t)b->index;
}

bool ms_identity_equal(const MsNames *names, const MsIdentity *a, const MsNames *other, const MsIdentity *b) {
  return compare_identity(names, a, other, b) == 0;
}

static int64_t compare_occurrence(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const MsCheckProgram *program = (const MsCheckProgram *)(const void *)env;
  const MsOccurrence *x = (const MsOccurrence *)(const void *)left;
  const MsOccurrence *y = (const MsOccurrence *)(const void *)right;
  const int64_t files = compare_names(program->names, program->modules.ptr[x->module].file, program->names, program->modules.ptr[y->module].file);
  if (files != 0) {
    return files;
  }
  if (x->offset != y->offset) {
    return x->offset < y->offset ? -1 : 1;
  }
  return compare_identity(program->names, &x->id, program->names, &y->id);
}

MsOccurrences ms_occurrence_index(MsArena *arena, MsCheckProgram *program, MsWrittenTypes *written) {
  Builder b = {.arena = arena, .program = program};
  b.methods = MS_ARENA_NEW_ARRAY(arena, MsIdentity, program->methods.len + 1);
  b.type_at = MS_ARENA_NEW_ARRAY(arena, uint32_t *, program->user_modules + 1);
  for (uint32_t module = 0; module < program->user_modules; module++) {
    b.type_at[module] = MS_ARENA_NEW_ARRAY(arena, uint32_t, program->modules.ptr[module].tree->node_count + 1);
  }
  for (size_t index = 0; index < program->type_refs.len; index++) {
    const MsTypeRefRecord *site = &program->type_refs.ptr[index];
    uint32_t *at = &b.type_at[site->module][site->node];
    if (*at == 0 || (program->type_refs.ptr[*at - 1].ty == MS_TY_NONE && site->ty != MS_TY_NONE)) {
      *at = (uint32_t)index + 1;
    }
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    declare_symbols(&b, module);
  }
  for (uint32_t module = 0; module < program->user_modules; module++) {
    walk_module(&b, module);
  }
  declare_methods(&b);
  type_sites(&b, written);
  ms_sort((uint8_t *)b.out.ptr, b.out.len, sizeof(MsOccurrence), compare_occurrence, (uint8_t *)program);
  size_t kept = 0;
  for (size_t index = 0; index < b.out.len; index++) {
    const MsOccurrence *last = kept > 0 ? &b.out.ptr[kept - 1] : NULL;
    const MsOccurrence *current = &b.out.ptr[index];
    if (last == NULL || last->module != current->module || last->offset != current->offset ||
        !ms_identity_equal(program->names, &last->id, program->names, &current->id)) {
      b.out.ptr[kept++] = *current;
    }
  }
  b.out.len = kept;
  return b.out;
}

const MsOccurrence *ms_occurrence_at(const MsCheckProgram *program, const MsOccurrences *index, uint32_t module, size_t offset) {
  /* The first entry past every one of `module` that starts at or before `offset`; names do not overlap, so the entries
   * that cover `offset` are the run just before it that shares one start. */
  const MsSpan file = ms_names_span(program->names, program->modules.ptr[module].file);
  size_t low = 0, high = index->len;
  while (low < high) {
    const size_t middle = low + (high - low) / 2;
    const MsOccurrence *entry = &index->ptr[middle];
    const int64_t files = entry->module == module ? 0 : ms_span_compare(ms_names_span(program->names, program->modules.ptr[entry->module].file), file);
    if (files < 0 || (files == 0 && entry->offset <= offset)) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  if (low == 0 || index->ptr[low - 1].module != module || offset >= index->ptr[low - 1].end) {
    return NULL;
  }
  size_t first = low - 1;
  while (first > 0 && index->ptr[first - 1].module == module && index->ptr[first - 1].offset == index->ptr[low - 1].offset) {
    first--;
  }
  return &index->ptr[first];
}

const MsMethodEntry *ms_occurrence_method(const MsCheckProgram *program, const MsIdentity *id) {
  for (size_t index = 0; id->kind == MS_ID_METHOD && index < program->methods.len; index++) {
    const MsMethodEntry *entry = &program->methods.ptr[index];
    if (entry->source != NULL && entry->source->pos.offset == id->offset && program->modules.ptr[entry->module].file == id->file) {
      return entry;
    }
  }
  return NULL;
}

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
