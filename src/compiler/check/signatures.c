/* compiler/check/signatures.c: bounds, defaults and the signatures of declarations.
 *
 * After the type variables exist, each type variable gets its bounds and default type, each record gets its
 * field types, each enum its cases, each interface its operations, and each function its function type.
 * Signatures resolve in declaration order; a reference to a type declared later needs nothing but that type's
 * variables, which the earlier pass made. Unknown names are reported for the program's own modules. */
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/walk.h"

/* The most type parameters a function declares (a method counts its receiver's): the checker and the lowerer bind a
 * call's variables in 16-slot arrays, and a function past them lost the extra variables and failed in lowering. */
enum { MAX_FUNCTION_TYPE_PARAMS = 16 };

static void resolve_bounds(Resolver *resolver, const MsSymbol *symbol) {
  MsCheckProgram *program = resolver->program;
  const MsTypeParams params = ms_check_decl_type_params(symbol->decl);
  if (resolver->report && symbol->kind == MS_SYMBOL_FN && symbol->var_count > MAX_FUNCTION_TYPE_PARAMS &&
      params.len > 0) {
    const uint32_t at = params.len > MAX_FUNCTION_TYPE_PARAMS ? MAX_FUNCTION_TYPE_PARAMS : params.len - 1;
    ms_check_reportf(program, resolver->module, params.ptr[at]->pos, MS_CHECK_TYPE,
                     "a function takes at most 16 type parameters; group related ones into a record type");
  }
  const size_t scope = resolver->names.len - (params.len < symbol->var_count ? params.len : symbol->var_count);
  bool defaulted = false;
  for (uint32_t index = 0; index < params.len && index < symbol->var_count; index++) {
    MsTyVariable *variable =
        ms_ty_variable(&program->types, program->symbol_vars.ptr[symbol->var_at + index]);
    variable->bounds.len = 0; /* the settling rounds resolve a variable's bounds again */
    for (uint32_t bound = 0; bound < params.ptr[index]->bounds.len; bound++) {
      const MsTy resolved = resolver_bound(resolver, params.ptr[index]->bounds.ptr[bound]);
      if (resolved != MS_TY_NONE) {
        ms_ty_list_push(&variable->bounds, resolved);
      }
    }
    if (params.ptr[index]->def == NULL) {
      if (defaulted && resolver->report) {
        ms_check_reportf(program, resolver->module, params.ptr[index]->pos, MS_CHECK_TYPE,
                         "type parameter %N needs a default because an earlier parameter has one; give %N a default or move it before the defaulted parameters",
                         params.ptr[index]->name, params.ptr[index]->name);
      }
      continue;
    }
    defaulted = true;
    /* a default sees the receiver's variables and the parameters before it, not itself or those after */
    const size_t names = resolver->names.len;
    const size_t types = resolver->types.len;
    resolver->names.len = scope + index;
    resolver->types.len = scope + index;
    variable->default_ty = resolver_type(resolver, params.ptr[index]->def);
    resolver->names.len = names;
    resolver->types.len = types;
    if (resolver->report && variable->default_ty != MS_TY_NONE) {
      ms_pending_default_list_push(&program->pending_defaults, (MsPendingDefault){
          .module = resolver->module, .pos = params.ptr[index]->def->pos, .variable = variable->default_ty,
          .owner = program->symbol_vars.ptr[symbol->var_at + index]});
    }
  }
}

static void resolve_enum(Resolver *resolver, MsDef *def, const MsDecl *decl) {
  for (uint32_t index = 0; index < decl->u.enumeration.cases.len; index++) {
    const MsCase *source = decl->u.enumeration.cases.ptr[index];
    MsTyCase checked = {.name = source->name};
    resolver_params(resolver, source->fields, &checked.fields);
    ms_ty_case_list_push(&def->cases, checked);
  }
}

/* Whether the written type `type` mentions `Self` anywhere, including inside arguments and function types. */
static bool mentions_self(const MsCheckProgram *program, const MsTypeRef *type) {
  if (type == NULL) {
    return false;
  }
  if (ms_span_is_text(ms_names_span(program->names, type->name), "Self")) {
    return true;
  }
  for (uint32_t at = 0; at < type->args.len; at++) {
    if (mentions_self(program, type->args.ptr[at])) {
      return true;
    }
  }
  for (uint32_t at = 0; at < type->params.len; at++) {
    if (mentions_self(program, type->params.ptr[at]->ty)) {
      return true;
    }
  }
  return mentions_self(program, type->result);
}

/* `Self` is limited to whole parameter and result types, the positions where a call can substitute the implementing type. */
static bool self_misplaced(const MsCheckProgram *program, const MsFunc *func) {
  for (uint32_t at = 0; at < func->params.len; at++) {
    const MsTypeRef *type = func->params.ptr[at]->ty;
    const bool whole = type != NULL && type->args.len == 0 && type->params.len == 0 &&
                       ms_span_is_text(ms_names_span(program->names, type->name), "Self");
    if (!whole && mentions_self(program, type)) {
      return true;
    }
  }
  const MsTypeRef *result = func->result;
  const bool whole = result != NULL && result->args.len == 0 && result->params.len == 0 &&
                     ms_span_is_text(ms_names_span(program->names, result->name), "Self");
  return !whole && mentions_self(program, result);
}

static void resolve_interface(Resolver *resolver, MsDef *def, const MsDecl *decl, MsTy self) {
  resolver->self = self;
  for (uint32_t index = 0; index < decl->u.iface.methods.len; index++) {
    const MsMethod *method = decl->u.iface.methods.ptr[index];
    const size_t mark = resolver->names.len;
    MsTyList own = {0};
    for (uint32_t at = 0; at < method->func.type_params.len; at++) {
      const MsTypeParam *param = method->func.type_params.ptr[at];
      const MsName id = ms_check_unique_id(resolver->program, "var");
      const MsTy variable = ms_ty_variable_new(&resolver->program->types, param->name, id);
      ms_ty_list_push(&own, variable);
      ms_name_list_push(&resolver->names, param->name);
      ms_ty_list_push(&resolver->types, variable);
    }
    for (uint32_t at = 0; at < method->func.type_params.len; at++) {
      const MsTypeParam *param = method->func.type_params.ptr[at];
      MsTyVariable *record = ms_ty_variable(&resolver->program->types, own.ptr[at]);
      for (uint32_t bound = 0; bound < param->bounds.len; bound++) {
        const MsTy resolved = resolver_bound(resolver, param->bounds.ptr[bound]);
        if (resolved != MS_TY_NONE) {
          ms_ty_list_push(&record->bounds, resolved);
        }
      }
      if (param->def != NULL) {
        record->default_ty = resolver_type(resolver, param->def);
      }
    }
    const MsTy ty = resolver_function(resolver, method->func.params, method->func.result);
    if (self_misplaced(resolver->program, &method->func)) {
      ms_check_reportf(resolver->program, resolver->module, method->pos, MS_CHECK_TYPE,
                       "Self can only be a whole parameter or result type of an interface operation; write 'other: Self', not 'List[Self]'");
    }
    ms_name_list_truncate(&resolver->names, mark);
    ms_ty_list_truncate(&resolver->types, mark);
    ms_operation_list_push(&def->operations, (MsOperation){.name = method->func.name, .ty = ty,
                                                           .decl = {resolver->module, method->id}, .variables = own});
  }
  resolver->self = MS_TY_NONE;
}

static void resolve_symbol(Resolver *resolver, MsSymbol *symbol) {
  const MsDecl *decl = symbol->decl;
  const size_t mark = resolver->names.len;
  resolver_enter_symbol(resolver, symbol);
  MsDef *def = symbol->def != 0 ? ms_defs_get(&resolver->program->defs, symbol->def) : NULL;
  switch ((MsDeclKind)decl->kind) {
  case MS_D_FN:
    symbol->ty = resolver_function(resolver, decl->u.fn.params, decl->u.fn.result);
    break;
  case MS_D_TYPE: {
    const bool prev_arr = resolver->allow_c_array;
    resolver->allow_c_array = decl->u.type.external;
    resolver_params(resolver, decl->u.type.fields, &def->fields);
    resolver->allow_c_array = prev_arr;
    break;
  }
  case MS_D_ENUM:
    resolve_enum(resolver, def, decl);
    break;
  case MS_D_INTERFACE:
    resolve_interface(resolver, def, decl, symbol->ty);
    break;
  case MS_D_ALIAS:
  case MS_D_CONST:
  case MS_D_IMPL:
  case MS_D_TEST:
    break;
  }
  ms_name_list_truncate(&resolver->names, mark);
  ms_ty_list_truncate(&resolver->types, mark);
}

/* An alias of a union is a type set: its members are the resolved targets. */
void resolver_resolve_alias(Resolver *resolver, MsSymbol *symbol) {
  MsCheckProgram *program = resolver->program;
  const MsDecl *decl = symbol->decl;
  if (symbol->alias_state == 2) {
    return;
  }
  if (symbol->alias_state == 1) { /* reached again through its own target */
    ms_check_reportf(program, resolver->module, decl->pos, MS_CHECK_RESOLUTION,
                     "type alias %N refers to itself; an alias names another type, so break the cycle with a type or enum",
                     decl->u.alias.name);
    return;
  }
  symbol->alias_state = 1;
  if (decl->u.alias.targets.len == 1) {
    /* A single target is another name for that type, over the alias's own variables. */
    const size_t mark = resolver->names.len;
    resolver_enter_symbol(resolver, symbol);
    const bool allowed = resolver->allow_type_set;
    resolver->allow_type_set = true;
    symbol->ty = resolver_type(resolver, decl->u.alias.targets.ptr[0]);
    if (ms_span_is_text(ms_names_span(program->names, program->modules.ptr[symbol->module].id), "@std/c.ms")) {
      const MsSpan aname = ms_names_span(program->names, decl->u.alias.name);
#if defined(_WIN32)
      if (ms_span_is_text(aname, "CLong")) {
        symbol->ty = resolver_primitive(program, MS_BUILTIN_Int32);
      } else if (ms_span_is_text(aname, "CULong")) {
        symbol->ty = resolver_primitive(program, MS_BUILTIN_UInt32);
      }
#endif
#if defined(__linux__) && defined(__aarch64__)
      if (ms_span_is_text(aname, "CChar")) {
        symbol->ty = resolver_primitive(program, MS_BUILTIN_UInt8);
      }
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
  for (uint32_t index = 0; index < decl->u.alias.targets.len; index++) {
    const bool allowed = resolver->allow_type_set;
    resolver->allow_type_set = true;
    ms_ty_list_push(&members, resolver_type(resolver, decl->u.alias.targets.ptr[index]));
    resolver->allow_type_set = allowed;
  }
  const MsTyDesc desc = {.name = decl->u.alias.name, .id = decl->u.alias.name, .kind = MS_TY_CONTRACT,
                         .builtin = MS_BUILTIN_TypeSet, .args = members.ptr, .arg_count = (uint32_t)members.len};
  symbol->ty = ms_ty_intern(&program->types, &desc);
  symbol->alias_state = 2;
  ms_ty_list_free(&members);
}

static void resolve_all_bounds(Resolver *resolver, uint32_t module) {
  MsCheckProgram *program = resolver->program;
  const MsSymbolId from = program->modules.ptr[module].symbols_from, to = program->modules.ptr[module].symbols_to;
  for (MsSymbolId id = from; id < to; id++) {
    if (program->symbols.ptr[id].module != module) {
      continue;
    }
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
  /* Only the declare pass adds symbols, one module at a time, so a module's own are one range. */
  const MsSymbolId from = program->modules.ptr[module].symbols_from, to = program->modules.ptr[module].symbols_to;
  for (MsSymbolId id = from; id < to; id++) {
    if (program->symbols.ptr[id].module == module && program->symbols.ptr[id].decl->kind == MS_D_ALIAS) {
      resolver_resolve_alias(&resolver, &program->symbols.ptr[id]);
    }
  }
  resolver_free(&resolver);
}

void ms_check_signatures(MsCheckProgram *program, uint32_t module) {
  Resolver resolver;
  resolver_init(&resolver, program, module);
  const MsSymbolId from = program->modules.ptr[module].symbols_from, to = program->modules.ptr[module].symbols_to;
  /* A default may name a type declared later, whose own default is not known yet: settle the defaults silently until
   * they stop changing, then resolve once more with reports. */
  const bool reporting = resolver.report;
  const size_t pending_defaults = program->pending_defaults.len;
  const size_t pending_bounds = program->pending_bounds.len;
  resolver.report = false;
  for (size_t round = 0; round < 8; round++) {
    uint64_t before = 0;
    uint64_t after = 0;
    for (MsSymbolId id = from; id < to; id++) {
      const MsSymbol *symbol = &program->symbols.ptr[id];
      for (uint32_t at = 0; symbol->module == module && at < symbol->var_count; at++) {
        before = before * 31 + ms_ty_variable(&program->types, program->symbol_vars.ptr[symbol->var_at + at])->default_ty;
      }
    }
    resolve_all_bounds(&resolver, module);
    for (MsSymbolId id = from; id < to; id++) {
      const MsSymbol *symbol = &program->symbols.ptr[id];
      for (uint32_t at = 0; symbol->module == module && at < symbol->var_count; at++) {
        after = after * 31 + ms_ty_variable(&program->types, program->symbol_vars.ptr[symbol->var_at + at])->default_ty;
      }
    }
    if (before == after) {
      break;
    }
  }
  resolver.report = reporting;
  program->pending_defaults.len = pending_defaults; /* the settling rounds queue nothing to report */
  program->pending_bounds.len = pending_bounds;
  resolve_all_bounds(&resolver, module);
  for (MsSymbolId id = from; id < to; id++) {
    if (program->symbols.ptr[id].module == module) {
      resolve_symbol(&resolver, &program->symbols.ptr[id]);
    }
  }
  resolver_free(&resolver);
}

/* ---- finite generic applications of declarations and functions (from recursion.c) ---- */

typedef struct Edge {
  MsSymbolId owner;
  MsSymbolId target;
  const MsTy *args; /* the arguments written at the mention, copied to the arena */
  size_t arg_count;
  bool plain;      /* an expression of a function body: the diagnostic names no field */
  MsPos pos;
  MsName part[2];  /* the case and the field, the field, or the operation: the end of the diagnostic's name */
} Edge;

MS_LIST_DEFINE(EdgeList, edge_list, Edge)

typedef struct Node {
  bool present;
  bool recursive;
  EdgeList edges;     /* owned */
  const MsTy *variables; /* the declaration's type variables */
  size_t variable_count;
  const MsTy *active; /* the arguments of the application being followed, or NULL */
  size_t active_count;
} Node;

typedef struct Pass {
  MsCheckProgram *program;
  Node *nodes;      /* owned: by symbol id */
  MsTyList visited; /* owned: the applications already followed, as interned types */
  EdgeList reported; /* owned: the edges already reported */
} Pass;

static bool is_node(const MsCheckProgram *program, MsSymbolId id) {
  const MsSymbol *symbol = &program->symbols.ptr[id];
  return ms_check_is_user_module(program, symbol->module) && symbol->kind == MS_SYMBOL_TYPE && symbol->def != 0 && symbol->decl != NULL &&
         (symbol->decl->kind == MS_D_TYPE || symbol->decl->kind == MS_D_ENUM || symbol->decl->kind == MS_D_INTERFACE);
}

/* Adds an edge for every declaration `ty` mentions, nested arguments and function parts included. */
static void collect(Pass *pass, MsSymbolId owner, MsTy ty, MsPos pos, MsName first, MsName second) {
  const MsCheckProgram *program = pass->program;
  const MsTyTable *types = &program->types;
  if (ty == MS_TY_NONE) {
    return;
  }
  const MsTyKind kind = ms_ty_kind(types, ty);
  const uint32_t def = kind == MS_TY_TYPE || kind == MS_TY_ALTERNATIVE || kind == MS_TY_CONTRACT ? ms_ty_row(types, ty)->def : 0;
  if (def != 0) {
    const MsSymbolId target = ms_defs_get(&program->defs, def)->symbol;
    if (target != 0 && pass->nodes[target].present) {
      const size_t count = ms_ty_arg_count(types, ty);
      MsTy *copy = MS_ARENA_NEW_ARRAY(&pass->program->arena, MsTy, count + 1);
      for (size_t at = 0; at < count; at++) {
        copy[at] = ms_ty_args(types, ty)[at];
      }
      edge_list_push(&pass->nodes[owner].edges, (Edge){.owner = owner, .target = target, .args = copy, .arg_count = count, .pos = pos, .part = {first, second}});
    }
  }
  for (size_t index = 0; index < ms_ty_arg_count(types, ty); index++) {
    collect(pass, owner, ms_ty_args(types, ty)[index], pos, first, second);
  }
  for (size_t index = 0; index < ms_ty_param_count(types, ty); index++) {
    collect(pass, owner, ms_ty_params(types, ty)[index].ty, pos, first, second);
  }
  collect(pass, owner, ms_ty_result(types, ty), pos, first, second);
}

/* The edges of one declaration: its fields, its case fields and its operations. */
static void collect_declaration(Pass *pass, MsSymbolId id) {
  const MsSymbol *symbol = &pass->program->symbols.ptr[id];
  const MsDef *def = ms_defs_get(&pass->program->defs, symbol->def);
  const MsDecl *decl = symbol->decl;
  for (size_t index = 0; decl->kind == MS_D_TYPE && index < def->fields.len && index < decl->u.type.fields.len; index++) {
    collect(pass, id, def->fields.ptr[index].ty, decl->u.type.fields.ptr[index]->pos, def->fields.ptr[index].name, MS_NAME_EMPTY);
  }
  for (size_t index = 0; decl->kind == MS_D_ENUM && index < def->cases.len && index < decl->u.enumeration.cases.len; index++) {
    const MsTyCase *row = &def->cases.ptr[index];
    const MsCase *written = decl->u.enumeration.cases.ptr[index];
    for (size_t at = 0; at < row->fields.len && at < written->fields.len; at++) {
      collect(pass, id, row->fields.ptr[at].ty, written->fields.ptr[at]->pos, row->name, row->fields.ptr[at].name);
    }
  }
  for (size_t index = 0; decl->kind == MS_D_INTERFACE && index < def->operations.len && index < decl->u.iface.methods.len; index++) {
    collect(pass, id, def->operations.ptr[index].ty, decl->u.iface.methods.ptr[index]->pos, def->operations.ptr[index].name, MS_NAME_EMPTY);
  }
}

/* Marks the nodes that can reach a cycle: removing nodes without outgoing edges, and their incoming edges, leaves
 * exactly those. */
static void mark_recursive(Pass *pass) {
  const size_t count = pass->program->symbols.len;
  bool changed = true;
  for (size_t id = 1; id < count; id++) {
    pass->nodes[id].recursive = pass->nodes[id].present;
  }
  while (changed) {
    changed = false;
    for (size_t id = 1; id < count; id++) {
      size_t live = 0;
      for (size_t at = 0; pass->nodes[id].recursive && at < pass->nodes[id].edges.len; at++) {
        live += pass->nodes[pass->nodes[id].edges.ptr[at].target].recursive ? 1 : 0;
      }
      if (pass->nodes[id].recursive && live == 0) {
        pass->nodes[id].recursive = false;
        changed = true;
      }
    }
  }
}

static MsTy application(Pass *pass, MsSymbolId id, const MsTy *args, size_t count) {
  return resolver_apply(pass->program, pass->program->symbols.ptr[id].ty, args, count);
}

static bool seen_before(Pass *pass, MsTy application_ty) {
  for (size_t index = 0; index < pass->visited.len; index++) {
    if (pass->visited.ptr[index] == application_ty) {
      return true;
    }
  }
  ms_ty_list_push(&pass->visited, application_ty);
  return false;
}

static bool same_arguments(const MsTy *left, size_t left_count, const MsTy *right, size_t right_count) {
  if (left_count != right_count) {
    return false;
  }
  for (size_t index = 0; index < left_count; index++) {
    if (left[index] != right[index]) {
      return false;
    }
  }
  return true;
}

static void report_edge(Pass *pass, const Edge *edge) {
  const MsCheckProgram *program = pass->program;
  for (size_t index = 0; index < pass->reported.len; index++) {
    if (pass->reported.ptr[index].pos.offset == edge->pos.offset &&
        program->symbols.ptr[pass->reported.ptr[index].owner].module == program->symbols.ptr[edge->owner].module) {
      return;
    }
  }
  edge_list_push(&pass->reported, *edge);
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append_text(&text, "recursive generic applications must preserve their parameters");
  if (edge->plain) {
    ms_strbuild_append_text(&text, "; a type may refer to itself only with the same type arguments (e.g. List[Node[T]] inside Node[T])");
  } else {
    ms_check_appendf(program, &text, " in %N", program->symbols.ptr[edge->owner].name);
    for (size_t index = 0; index < 2; index++) {
      if (edge->part[index] != MS_NAME_EMPTY) {
        ms_check_appendf(program, &text, ".%N", edge->part[index]);
      }
    }
    ms_strbuild_append_text(&text, "; keep the same type arguments in the same positions along a recursive cycle");
  }
  ms_check_report(pass->program, program->symbols.ptr[edge->owner].module, edge->pos,
                  MS_CHECK_TYPE, ms_strbuild_finish(&text));
}

/* Follows the application of `id` to `args`, comparing every mention of an active declaration with the application
 * that is active for it. */
static void visit(Pass *pass, MsSymbolId id, const MsTy *args, size_t count) {
  MsCheckProgram *program = pass->program;
  if (seen_before(pass, application(pass, id, args, count))) {
    return;
  }
  Node *node = &pass->nodes[id];
  node->active = args;
  node->active_count = count;
  for (size_t index = 0; index < node->edges.len; index++) {
    const Edge *edge = &node->edges.ptr[index];
    if (!pass->nodes[edge->target].recursive) {
      continue;
    }
    const size_t wanted = edge->arg_count;
    MsTy *next = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, wanted + 1);
    for (size_t at = 0; at < wanted; at++) {
      next[at] = ms_ty_subst(&program->types, edge->args[at], node->variables, args, count < node->variable_count ? count : node->variable_count);
    }
    const Node *target = &pass->nodes[edge->target];
    if (target->active != NULL) {
      if (!same_arguments(target->active, target->active_count, next, wanted)) {
        report_edge(pass, edge);
      }
      continue;
    }
    visit(pass, edge->target, next, wanted);
  }
  node->active = NULL;
}

/* Walks every node that can reach a cycle from its own variables, then frees the graph. */
static void finish(Pass *pass) {
  MsCheckProgram *program = pass->program;
  mark_recursive(pass);
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    if (pass->nodes[id].recursive) {
      visit(pass, id, pass->nodes[id].variables, pass->nodes[id].variable_count);
    }
  }
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    edge_list_free(&pass->nodes[id].edges);
  }
  ms_ty_list_free(&pass->visited);
  edge_list_free(&pass->reported);
}

void ms_check_finite_types(MsCheckProgram *program) {
  Pass pass = {.program = program};
  pass.nodes = MS_ARENA_NEW_ARRAY(&program->arena, Node, program->symbols.len + 1);
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    pass.nodes[id] = (Node){.present = is_node(program, id)};
    if (pass.nodes[id].present) {
      const MsDef *def = ms_defs_get(&program->defs, program->symbols.ptr[id].def);
      pass.nodes[id].variables = def->variables.ptr;
      pass.nodes[id].variable_count = def->variables.len;
    }
  }
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    if (pass.nodes[id].present) {
      collect_declaration(&pass, id);
    }
  }
  finish(&pass);
}

typedef struct Scan {
  Pass *pass;
  MsSymbolId owner;
  const MsFacts *facts;
  MsNode callee; /* the callee of the call being visited: its edge is the call's */
} Scan;

static bool is_generic_body(const MsCheckProgram *program, MsSymbolId id) {
  const MsSymbol *symbol = &program->symbols.ptr[id];
  if (!ms_check_is_user_module(program, symbol->module) || symbol->decl == NULL || symbol->var_count == 0) {
    return false;
  }
  return (symbol->kind == MS_SYMBOL_FN && symbol->decl->kind == MS_D_FN) || (symbol->kind == MS_SYMBOL_TYPE && symbol->decl->kind == MS_D_TYPE);
}

/* The node that declares `ref`, or 0. */
static MsSymbolId target_of(const Pass *pass, const MsRef *ref) {
  const MsSymbolId id = ms_check_decl_symbol(pass->program, ref->decl.module, ref->decl.node);
  return id != 0 && pass->nodes[id].present ? id : 0;
}

static void push_edge(Scan *scan, MsSymbolId target, const MsTy *args, size_t count, MsPos pos) {
  MsCheckProgram *program = scan->pass->program;
  MsTy *copy = MS_ARENA_NEW_ARRAY(&program->arena, MsTy, count + 1);
  for (size_t index = 0; index < count; index++) {
    copy[index] = args[index];
  }
  edge_list_push(&scan->pass->nodes[scan->owner].edges,
                 (Edge){.owner = scan->owner, .target = target, .args = copy, .arg_count = count, .plain = true, .pos = pos});
}

static void scan_call(Scan *scan, const MsExpr *expr) {
  const MsCall *call = ms_facts_call(scan->facts, expr->id);
  scan->callee = expr->u.call.callee->id;
  if (call == NULL || call->type_arg_count == 0 || (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_TYPE)) {
    return;
  }
  const MsSymbolId target = target_of(scan->pass, &call->callee);
  if (target != 0) {
    push_edge(scan, target, call->type_args, call->type_arg_count, expr->pos);
  }
}

/* `f[Args]` named as a value: the arguments are read back from its type. */
static void scan_value(Scan *scan, const MsExpr *expr) {
  const MsRef *ref = ms_facts_ref(scan->facts, expr->id);
  const MsCheckProgram *program = scan->pass->program;
  if (ref == NULL || ref->kind != MS_REF_FUNCTION) {
    return;
  }
  const MsSymbolId target = target_of(scan->pass, ref);
  const MsTy shown = ms_facts_type(scan->facts, expr->id);
  if (target == 0 || shown == MS_TY_NONE) {
    return;
  }
  const Node *node = &scan->pass->nodes[target];
  MsTy *bound = MS_ARENA_NEW_ARRAY(&scan->pass->program->arena, MsTy, node->variable_count + 1);
  if (ms_check_unify(&program->types, program->symbols.ptr[target].ty, shown, node->variables, node->variable_count, bound)) {
    push_edge(scan, target, bound, node->variable_count, expr->pos);
  }
}

static void on_scan_expr(void *context, const MsExpr *expr) {
  Scan *scan = context;
  if (expr->kind == MS_E_CALL) {
    scan_call(scan, expr);
  } else if (expr->kind == MS_E_APPLY && expr->u.apply.types.len != 0 && expr->id != scan->callee) {
    scan_value(scan, expr);
  }
}

void ms_check_finite_functions(MsCheckProgram *program) {
  Pass pass = {.program = program};
  pass.nodes = MS_ARENA_NEW_ARRAY(&program->arena, Node, program->symbols.len + 1);
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    const MsSymbol *symbol = &program->symbols.ptr[id];
    pass.nodes[id] = (Node){.present = is_generic_body(program, id)};
    pass.nodes[id].variables = program->symbol_vars.ptr + symbol->var_at;
    pass.nodes[id].variable_count = symbol->var_count;
  }
  for (MsSymbolId id = 1; id < program->symbols.len; id++) {
    if (pass.nodes[id].present) {
      Scan scan = {.pass = &pass, .owner = id, .facts = &program->modules.ptr[program->symbols.ptr[id].module].facts};
      const MsVisitor visitor = {.ctx = &scan, .expr = on_scan_expr};
      ms_walk_decl(&visitor, program->symbols.ptr[id].decl);
    }
  }
  finish(&pass);
}
