/* compiler/check/effects.c: dispatch target lookup, callable graph scan, and effect propagation. */
#include "compiler/check/effects_reach.h"

#include "base/chars.h"
#include "base/message.h"
#include "base/sort.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/effects_directives.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

#define REACH_NONE UINT32_MAX

/* ---- dispatch targets ---- */

static const MsDef *contract_def(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

static bool same_head(const MsCheckProgram *program, MsTy form, MsTy ty) {
  if (form == ty || ms_ty_kind(&program->types, form) == MS_TY_VARIABLE) {
    return true;
  }
  const MsDef *form_def = ms_check_def_of(program, form);
  const MsDef *ty_def = ms_check_def_of(program, ty);
  if (form_def != NULL || ty_def != NULL) {
    return form_def == ty_def;
  }
  return ms_ty_kind(&program->types, form) == ms_ty_kind(&program->types, ty) &&
         ms_ty_builtin(&program->types, form) == ms_ty_builtin(&program->types, ty);
}

void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx) {
  if (ty == MS_TY_NONE || ms_ty_kind(&program->types, ty) == MS_TY_VARIABLE) {
    return;
  }
  const MsMethodKeyList *named = &program->method_index.by_name;
  for (size_t low = ms_method_key_lower_bound(named, name); low < named->len && named->ptr[low].key == name; low++) {
    const MsMethodEntry *entry = &program->methods.ptr[named->ptr[low].entry];
    if (entry->source != NULL && same_head(program, entry->receiver, ty)) {
      visit(ctx, entry->module, entry->source->id);
    }
  }
}

static void implementors(const MsCheckProgram *program, const MsDef *contract, MsTy concrete, MsTargetFn visit,
                         void *ctx) {
  for (size_t index = 0; contract != NULL && index < contract->operations.len; index++) {
    ms_check_method_targets(program, concrete, contract->operations.ptr[index].name, visit, ctx);
  }
}

void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx) {
  implementors(program, contract_def(program, conversion->to), conversion->from, visit, ctx);
}

static const MsSymbol *function_symbol(const MsCheckProgram *program, const MsRef *ref) {
  if (ref->decl.module >= program->modules.len) {
    return NULL;
  }
  const MsModuleInfo *info = &program->modules.ptr[ref->decl.module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsSymbol *symbol = &program->symbols.ptr[id];
    if (symbol->decl != NULL && symbol->decl->id == ref->decl.node) {
      return symbol;
    }
  }
  return NULL;
}

static void closes(const MsCheckProgram *program, MsTy ty, uint32_t depth, MsTargetFn visit, void *ctx) {
  MsName close = MS_NAME_EMPTY;
  if (ms_names_find(program->names, ms_span_of_text("close"), &close)) {
    ms_check_method_targets(program, ty, close, visit, ctx);
  }
  const size_t count = ms_ty_arg_count(&program->types, ty);
  for (size_t index = 0; depth < 4 && index < count; index++) {
    closes(program, ms_ty_args(&program->types, ty)[index], depth + 1, visit, ctx);
  }
}

static void visit_bound_implementors(const MsCheckProgram *program, const MsCall *call, const MsTy *vars,
                                     size_t var_count, MsTargetFn visit, void *ctx) {
  for (uint32_t index = 0; index < call->type_arg_count && index < var_count; index++) {
    const MsTyRow *row = ms_ty_row(&program->types, vars[index]);
    const MsTy concrete = call->type_args[index];
    if (row->kind != MS_TY_VARIABLE || concrete == MS_TY_NONE) {
      continue;
    }
    const MsTyList *bounds = &program->types.variables.ptr[row->def].bounds;
    for (size_t bound = 0; bound < bounds->len; bound++) {
      implementors(program, contract_def(program, bounds->ptr[bound]), concrete, visit, ctx);
    }
  }
}

void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx) {
  if ((call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) || call->type_arg_count == 0) {
    return;
  }
  for (uint32_t index = 0; index < call->type_arg_count; index++) {
    closes(program, call->type_args[index], 0, visit, ctx);
  }
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbol *symbol = function_symbol(program, &call->callee);
    if (symbol != NULL) {
      visit_bound_implementors(program, call, program->symbol_vars.ptr + symbol->var_at, symbol->var_count, visit, ctx);
    }
    return;
  }
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method != NULL) {
    visit_bound_implementors(program, call, method->variables.ptr, method->variables.len, visit, ctx);
  }
}

/* ---- callable graph scan ---- */

typedef struct EffectScope {
  bool present;
  const MsSpan *patterns;
  uint32_t count;
} EffectScope;

typedef struct ReachEdge {
  uint32_t callee; /* index in nodes */
  MsPos pos;
} ReachEdge;

typedef struct ReachNode {
  MsName file;
  MsSpan label;
  MsPos pos;
  uint32_t module;
  uint32_t decl_node;
  const MsFunc *func;
  const MsDecl *decl;
  bool project;
  bool entry;
  bool indirect_call;
  bool shields_ffi;
  const MsSpan *declared;
  uint32_t declared_count;
  EffectScope allow_fn;
  EffectScope allow_file;
  EffectScope cap;
  const ReachEdge *edges;
  uint32_t edge_count;
} ReachNode;

typedef struct ScanEdge {
  uint32_t node;
  uint32_t callee;
  MsPos pos;
} ScanEdge;

typedef struct BitRows {
  uint64_t *data;
  uint32_t words;
} BitRows;

MS_LIST_DEFINE(NodeList, node_list, ReachNode)
MS_LIST_DEFINE(EdgeList, edge_list, ScanEdge)
MS_LIST_DEFINE(IssueList, issue_list, MsEffectDirectiveIssue)
MS_MAP_DEFINE(NodeIndex, node_index, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
MS_MAP_DEFINE(DefaultMap, default_map, uint64_t, const MsExpr *, ms_hash_u64_key, ms_equal_u64_key)

typedef struct Effects {
  const MsCheckProgram *program;
  MsArena *arena;
  NodeList nodes;
  NodeIndex by_decl;  /* (module, function or method node) -> node index */
  DefaultMap defaults; /* (module, default expr id) -> MsExpr * */
  EdgeList edges;
  IssueList issues;
  uint32_t module;
  uint32_t **line_starts;
  uint32_t *line_counts;
  MsDirectives *headers;
  bool *headers_loaded;
  uint32_t holder;
  bool use_override_pos;
  MsPos override_pos;
  uint32_t default_depth;
  const MsSpan *names; /* distinct declared effect names, sorted */
  uint32_t name_count;
  uint32_t ffi_bit;
  BitRows declared;
  BitRows inner;
  BitRows out;
} Effects;

static uint64_t decl_key(uint32_t module, uint32_t node) {
  return ((uint64_t)module << 32) | node;
}

static EffectScope scope_of(Effects *e, const MsDirectives *directives) {
  EffectScope scope = {.present = directives->has_allow, .count = (uint32_t)directives->allow.len};
  MsSpan *copy = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, directives->allow.len + 1);
  for (size_t index = 0; index < directives->allow.len; index++) {
    copy[index] = directives->allow.ptr[index];
  }
  scope.patterns = copy;
  return scope;
}

static void record_bad_directives(Effects *e, MsName file, const MsDirectives *directives) {
  for (size_t i = 0; i < directives->bad.len; i++) {
    const MsDirectiveBad bad = directives->bad.ptr[i];
    const MsSpan msg = ms_message_format(e->arena,
                                         "unknown or incomplete `// ms:` directive `%S`; use `// ms: allow_effect "
                                         "<pattern>` or `// ms: effect <name>`",
                                         bad.text);
    issue_list_push(&e->issues, (MsEffectDirectiveIssue){.file = file, .pos = bad.pos, .message = msg});
  }
}

static const MsDirectives *module_header(Effects *e, uint32_t module) {
  if (!e->headers_loaded[module]) {
    const MsModuleInfo *info = &e->program->modules.ptr[module];
    e->headers[module] = ms_directives_header(info->source);
    e->headers_loaded[module] = true;
    if (ms_check_is_user_module(e->program, module)) {
      record_bad_directives(e, info->file, &e->headers[module]);
    }
  }
  return &e->headers[module];
}

static bool allows_literal_ffi(const MsDirectives *directives) {
  if (!directives->has_allow) {
    return false;
  }
  for (size_t at = 0; at < directives->allow.len; at++) {
    if (ms_span_is_text(directives->allow.ptr[at], "ffi")) {
      return true;
    }
  }
  return false;
}

static bool is_runtime_intrinsic(const MsCheckProgram *program, uint32_t module, const MsDecl *decl) {
  if (decl->kind != MS_D_FN || !decl->u.fn.external || ms_check_is_user_module(program, module)) {
    return false;
  }
  const MsSpan link = ms_names_span(program->names, decl->u.fn.name);
  return ms_span_starts_with_text(link, "msrt_") || ms_span_starts_with_text(link, "msstd_");
}

static void add_node(Effects *e, uint32_t module, const MsDecl *decl, const MsMethod *method) {
  const MsModuleInfo *info = &e->program->modules.ptr[module];
  const bool user_mod = ms_check_is_user_module(e->program, module);
  const bool external_fn = method == NULL && decl->kind == MS_D_FN && decl->u.fn.external;
  const bool callable = (decl->kind == MS_D_FN && !external_fn) || method != NULL;
  const MsFunc *func = !callable ? NULL : method != NULL ? &method->func : &decl->u.fn;
  const MsPos at = method != NULL ? method->pos : decl->pos;
  const uint32_t node_id = method != NULL ? method->id : decl->id;
  if (e->line_starts[module] == NULL) {
    e->line_starts[module] = ms_line_starts(e->arena, info->source, &e->line_counts[module]);
  }
  MsDirectives above = ms_directives_above(info->source, e->line_starts[module], e->line_counts[module], at.line);
  const MsDirectives *header = module_header(e, module);
  if (user_mod) {
    record_bad_directives(e, info->file, &above);
    for (size_t i = 0; i < above.declared.len; i++) {
      if (ms_span_starts_with_text(above.declared.ptr[i], "std.")) {
        const MsSpan msg = ms_message_format(e->arena,
                                             "effect `%S` uses the reserved `std.` prefix; choose a project-specific "
                                             "name such as `db.write`",
                                             above.declared.ptr[i]);
        issue_list_push(&e->issues, (MsEffectDirectiveIssue){.file = info->file, .pos = at, .message = msg});
      }
    }
  }
  uint32_t declared_count = (uint32_t)above.declared.len;
  MsSpan *declared = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, above.declared.len + 1);
  bool declares_ffi = false;
  for (size_t index = 0; index < above.declared.len; index++) {
    declared[index] = above.declared.ptr[index];
    declares_ffi = declares_ffi || ms_span_is_text(declared[index], "ffi");
  }
  if (external_fn && !is_runtime_intrinsic(e->program, module, decl) && !declares_ffi) {
    declared[declared_count++] = ms_span_of_text("ffi");
    declares_ffi = true;
  }
  if (external_fn && declared_count == 0) {
    ms_directives_free(&above);
    return;
  }
  const MsSpan mod_id = ms_names_span(e->program->names, info->id);
  const bool unshielded_std = ms_span_is_text(mod_id, "@std/c.ms") || ms_span_starts_with_text(mod_id, "@std/c/") ||
                              ms_span_starts_with_text(mod_id, "@std/internal/");
  const bool lit_ffi = (!above.has_allow || allows_literal_ffi(&above)) &&
                       (!header->has_allow || allows_literal_ffi(header)) &&
                       (allows_literal_ffi(&above) || allows_literal_ffi(header));
  const bool shields_ffi =
      !user_mod && !external_fn && !declares_ffi && ms_span_starts_with_text(mod_id, "@std/") && !unshielded_std && lit_ffi;
  const MsName own_name = decl->kind == MS_D_FN     ? decl->u.fn.name
                          : decl->kind == MS_D_TYPE ? decl->u.type.name
                          : decl->kind == MS_D_CONST ? decl->u.konst.name
                                                    : MS_NAME_EMPTY;
  MsSpan label = ms_names_span(e->program->names, func != NULL ? func->name : own_name);
  if (method != NULL) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append(&text, ms_names_span(e->program->names, decl->u.impl.receiver->name));
    ms_strbuild_append_byte(&text, '.');
    ms_strbuild_append(&text, label);
    label = ms_arena_copy(e->arena, ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
  const ReachNode node = {.file = info->file,
                          .label = label,
                          .pos = at,
                          .module = module,
                          .decl_node = node_id,
                          .func = func,
                          .decl = decl,
                          .project = module < e->program->user_modules,
                          .entry = !info->from_package && method == NULL && user_mod && !external_fn &&
                                   ms_span_is_text(label, "main"),
                          .shields_ffi = shields_ffi,
                          .declared = declared,
                          .declared_count = declared_count,
                          .allow_fn = scope_of(e, &above),
                          .allow_file = scope_of(e, header),
                          .cap = {.present = info->from_package,
                                  .patterns = info->package_effects,
                                  .count = (uint32_t)info->package_effect_count}};
  node_index_put(&e->by_decl, decl_key(module, node_id), (uint32_t)e->nodes.len);
  node_list_push(&e->nodes, node);
  ms_directives_free(&above);
}

static void register_param_defaults(Effects *e, uint32_t module, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    if (params.ptr[i]->def != NULL) {
      default_map_put(&e->defaults, decl_key(module, params.ptr[i]->def->id), params.ptr[i]->def);
    }
  }
}

static void add_nodes(Effects *e) {
  const size_t nmod = e->program->modules.len;
  e->line_starts = MS_ARENA_NEW_ARRAY(e->arena, uint32_t *, nmod + 1);
  e->line_counts = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, nmod + 1);
  e->headers = MS_ARENA_NEW_ARRAY(e->arena, MsDirectives, nmod + 1);
  e->headers_loaded = MS_ARENA_NEW_ARRAY(e->arena, bool, nmod + 1);
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t module = 0; module < e->program->modules.len; module++) {
      const MsModule *tree = e->program->modules.ptr[module].tree;
      for (uint32_t index = 0; index < tree->ndecls; index++) {
        const MsDecl *decl = tree->decls[index];
        if (pass == 0) {
          if (decl->kind == MS_D_FN) {
            register_param_defaults(e, module, decl->u.fn.params);
            if (!decl->u.fn.external) {
              add_node(e, module, decl, NULL);
            }
          } else if (decl->kind == MS_D_TYPE) {
            register_param_defaults(e, module, decl->u.type.fields);
          } else if (decl->kind == MS_D_INTERFACE) {
            for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
              register_param_defaults(e, module, decl->u.iface.methods.ptr[at]->func.params);
            }
          }
          continue;
        }
        if ((decl->kind == MS_D_FN && decl->u.fn.external) || decl->kind == MS_D_TYPE || decl->kind == MS_D_CONST) {
          add_node(e, module, decl, NULL);
        }
        for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
          register_param_defaults(e, module, decl->u.impl.methods.ptr[at]->func.params);
          if (!decl->u.impl.methods.ptr[at]->func.external) {
            add_node(e, module, decl, decl->u.impl.methods.ptr[at]);
          }
        }
      }
    }
  }
}

typedef struct Target {
  Effects *e;
  MsPos pos;
} Target;

static void note_target(void *context, uint32_t module, uint32_t node) {
  Target *t = context;
  const uint32_t *found = node_index_get(&t->e->by_decl, decl_key(module, node));
  if (found != NULL) {
    edge_list_push(&t->e->edges, (ScanEdge){.node = t->e->holder,
                                             .callee = *found,
                                             .pos = t->e->use_override_pos ? t->e->override_pos : t->pos});
  }
}

static void note_target_user_only(void *context, uint32_t module, uint32_t node) {
  Target *t = context;
  if (ms_check_is_user_module(t->e->program, module)) {
    note_target(context, module, node);
  }
}

static void note_implicit_method(Effects *e, MsTy ty, const char *method_name, MsPos pos, bool user_only) {
  MsName name = MS_NAME_EMPTY;
  if (ty != MS_TY_NONE && ms_names_find(e->program->names, ms_span_of_text(method_name), &name)) {
    ms_check_method_targets(e->program, ty, name, user_only ? note_target_user_only : note_target, &(Target){e, pos});
  }
}

static void visit_expr(void *context, const MsExpr *expr);
static void visit_stmt(void *context, const MsStmt *stmt);

static void walk_default_arg(Effects *e, MsNodeRef def_ref, MsPos call_pos) {
  if (e->default_depth >= 8) {
    return;
  }
  const MsExpr *const *found = default_map_get(&e->defaults, decl_key(def_ref.module, def_ref.node));
  if (found == NULL || *found == NULL) {
    return;
  }
  const uint32_t saved_module = e->module;
  const bool saved_override = e->use_override_pos;
  const MsPos saved_pos = e->override_pos;
  e->module = def_ref.module;
  if (!e->use_override_pos) {
    e->use_override_pos = true;
    e->override_pos = call_pos;
  }
  e->default_depth++;
  ms_walk_expr(&(MsVisitor){.ctx = e, .expr = visit_expr, .stmt = visit_stmt}, *found);
  e->default_depth--;
  e->module = saved_module;
  e->use_override_pos = saved_override;
  e->override_pos = saved_pos;
}

static void visit_expr(void *context, const MsExpr *expr) {
  Effects *e = context;
  const MsFacts *facts = &e->program->modules.ptr[e->module].facts;
  if (expr->id >= facts->node_count) {
    return;
  }
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(facts, expr->id);
    if (call != NULL) {
      const MsRef *cr = &call->callee;
      if (cr->kind == MS_REF_FUNCTION || cr->kind == MS_REF_METHOD || cr->kind == MS_REF_TYPE ||
          cr->kind == MS_REF_CONSTANT || cr->kind == MS_REF_NATIVE) {
        note_target(&(Target){e, expr->pos}, cr->decl.module, cr->decl.node);
      }
      ms_check_instantiation_targets(e->program, call, note_target, &(Target){e, expr->pos});
      if (cr->kind == MS_REF_OPERATION || cr->kind == MS_REF_LOCAL || cr->kind == MS_REF_PARAM ||
          cr->kind == MS_REF_FIELD || cr->kind == MS_REF_NONE) {
        e->nodes.ptr[e->holder].indirect_call = true;
      }
      for (uint32_t a = 0; a < call->arg_count; a++) {
        if (call->args[a].source == MS_ARG_DEFAULT) {
          walk_default_arg(e, call->args[a].node, expr->pos);
        }
      }
    }
  } else if (expr->kind == MS_E_BINARY) {
    if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
      note_implicit_method(e, ms_facts_type(facts, expr->u.bin.left->id), "equals", expr->pos, false);
    } else if (expr->op == MS_B_LT || expr->op == MS_B_LE || expr->op == MS_B_GT || expr->op == MS_B_GE) {
      note_implicit_method(e, ms_facts_type(facts, expr->u.bin.left->id), "compare", expr->pos, false);
    }
  } else if (expr->kind == MS_E_MEMBER && expr->u.member.left->id < facts->node_count) {
    /* a field through a C pointer is a read (or write) of C memory: it carries the effect of the pointer's `read` */
    const MsTy left = ms_facts_read_type(facts, expr->u.member.left->id);
    const MsRef *field = ms_facts_ref(facts, expr->id);
    if (field != NULL && field->kind == MS_REF_FIELD &&
        (ms_ty_is(&e->program->types, left, MS_BUILTIN_Ptr) || ms_ty_is(&e->program->types, left, MS_BUILTIN_ConstPtr))) {
      note_implicit_method(e, left, "read", expr->pos, false);
    }
  } else if (expr->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL) {
        note_implicit_method(e, ms_facts_type(facts, expr->u.text.ptr[i].expr->id), "to_string",
                             expr->u.text.ptr[i].expr->pos, false);
      }
    }
  }
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  if (ref != NULL && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_METHOD || ref->kind == MS_REF_TYPE ||
                      ref->kind == MS_REF_CONSTANT || ref->kind == MS_REF_NATIVE)) {
    note_target(&(Target){e, expr->pos}, ref->decl.module, ref->decl.node);
  }
  const MsConversion *conversion = ms_facts_conversion(facts, expr->id);
  if (conversion != NULL && conversion->kind == MS_CONV_INTERFACE_VIEW) {
    ms_check_view_targets(e->program, conversion, note_target, &(Target){e, expr->pos});
  }
}

static void visit_stmt(void *context, const MsStmt *stmt) {
  Effects *e = context;
  const MsFacts *facts = &e->program->modules.ptr[e->module].facts;
  if (stmt->kind == MS_S_FOR && stmt->u.each.iter != NULL && stmt->u.each.iter->id < facts->node_count) {
    note_implicit_method(e, ms_facts_type(facts, stmt->u.each.iter->id), "next", stmt->pos, false);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL && stmt->u.bind.value->id < facts->node_count) {
    note_implicit_method(e, ms_facts_type(facts, stmt->u.bind.value->id), "close", stmt->pos, true);
  }
}

static void collect_edges(Effects *e) {
  const MsVisitor visitor = {.ctx = e, .expr = visit_expr, .stmt = visit_stmt};
  for (uint32_t node = 0; node < e->nodes.len; node++) {
    e->holder = node;
    e->module = e->nodes.ptr[node].module;
    const MsFunc *func = e->nodes.ptr[node].func;
    if (func != NULL) {
      ms_walk_block(&visitor, func->body);
    } else if (e->nodes.ptr[node].decl->kind == MS_D_CONST) {
      ms_walk_expr(&visitor, e->nodes.ptr[node].decl->u.konst.value);
    }
  }
  size_t index = 0;
  while (index < e->edges.len) {
    const uint32_t node = e->edges.ptr[index].node;
    size_t end = index;
    while (end < e->edges.len && e->edges.ptr[end].node == node) {
      end++;
    }
    ReachEdge *edges = MS_ARENA_NEW_ARRAY(e->arena, ReachEdge, end - index);
    uint32_t count = 0;
    for (size_t at = index; at < end; at++) {
      bool seen = false;
      for (uint32_t prior = 0; prior < count && !seen; prior++) {
        seen = edges[prior].callee == e->edges.ptr[at].callee;
      }
      if (!seen) {
        edges[count++] = (ReachEdge){.callee = e->edges.ptr[at].callee, .pos = e->edges.ptr[at].pos};
      }
    }
    e->nodes.ptr[node].edges = edges;
    e->nodes.ptr[node].edge_count = count;
    index = end;
  }
}

/* ---- effect propagation and shortest violation path search ---- */

static inline bool bits_has(const BitRows *rows, uint32_t row, uint32_t bit) {
  return (rows->data[(size_t)row * rows->words + bit / 64] >> (bit % 64)) & 1;
}

static inline void bits_set(BitRows *rows, uint32_t row, uint32_t bit) {
  rows->data[(size_t)row * rows->words + bit / 64] |= UINT64_C(1) << (bit % 64);
}

static BitRows new_rows(MsArena *arena, size_t count, uint32_t words) {
  return (BitRows){.data = MS_ARENA_NEW_ARRAY(arena, uint64_t, count * words + 1), .words = words};
}

static bool row_any(const BitRows *rows, uint32_t row) {
  for (uint32_t word = 0; word < rows->words; word++) {
    if (rows->data[(size_t)row * rows->words + word] != 0) {
      return true;
    }
  }
  return false;
}

static int64_t compare_by_label(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const Effects *e = (const Effects *)(void *)env;
  uint32_t left = 0, right = 0;
  __builtin_memcpy(&left, a, sizeof left);
  __builtin_memcpy(&right, b, sizeof right);
  return ms_span_compare(e->nodes.ptr[left].label, e->nodes.ptr[right].label);
}

static uint32_t reach_path(Effects *e, uint32_t start, uint32_t bit, const uint32_t **path) {
  const uint32_t n = (uint32_t)e->nodes.len;
  uint32_t *parent = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, n);
  uint32_t *queue = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, n);
  uint32_t *next = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, n);
  for (uint32_t index = 0; index < n; index++) {
    parent[index] = REACH_NONE;
  }
  uint32_t head = 0, tail = 0;
  queue[tail++] = start;
  while (head < tail) {
    const uint32_t at = queue[head++];
    const ReachNode *node = &e->nodes.ptr[at];
    uint32_t count = 0;
    for (uint32_t edge = 0; edge < node->edge_count; edge++) {
      const uint32_t callee = node->edges[edge].callee;
      if (bits_has(&e->out, callee, bit) && callee != start && parent[callee] == REACH_NONE) {
        next[count++] = callee;
      }
    }
    ms_sort((uint8_t *)next, count, sizeof(uint32_t), compare_by_label, (uint8_t *)(void *)e);
    for (uint32_t index = 0; index < count; index++) {
      const uint32_t callee = next[index];
      if (parent[callee] != REACH_NONE) {
        continue;
      }
      parent[callee] = at;
      if (bits_has(&e->declared, callee, bit)) {
        uint32_t length = 1;
        for (uint32_t cur = callee; cur != start; cur = parent[cur]) {
          length++;
        }
        uint32_t *nodes = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, length);
        for (uint32_t pos = length, cur = callee; pos > 0; pos--, cur = parent[cur]) {
          nodes[pos - 1] = cur;
        }
        *path = nodes;
        return length;
      }
      queue[tail++] = callee;
    }
  }
  uint32_t *alone = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, 1);
  alone[0] = start;
  *path = alone;
  return 1;
}

typedef struct Callers {
  uint32_t *start;
  uint32_t *list;
} Callers;

static Callers build_callers(const Effects *e) {
  const uint32_t n = (uint32_t)e->nodes.len;
  Callers callers = {.start = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 2)};
  size_t total = 0;
  for (uint32_t node = 0; node < n; node++) {
    for (uint32_t edge = 0; edge < e->nodes.ptr[node].edge_count; edge++) {
      callers.start[e->nodes.ptr[node].edges[edge].callee + 1]++;
      total++;
    }
  }
  for (uint32_t node = 0; node < n; node++) {
    callers.start[node + 1] += callers.start[node];
  }
  callers.list = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, total + 1);
  uint32_t *fill = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 1);
  for (uint32_t node = 0; node < n; node++) {
    for (uint32_t edge = 0; edge < e->nodes.ptr[node].edge_count; edge++) {
      const uint32_t callee = e->nodes.ptr[node].edges[edge].callee;
      callers.list[callers.start[callee] + fill[callee]++] = node;
    }
  }
  return callers;
}

static bool pass_up(Effects *e, uint32_t callee, uint32_t caller) {
  const bool keeps_own = row_any(&e->declared, caller);
  const bool shields = e->nodes.ptr[caller].shields_ffi && e->ffi_bit != REACH_NONE;
  const uint32_t ffi_word = shields ? e->ffi_bit / 64 : 0;
  const uint64_t ffi_mask = shields ? (UINT64_C(1) << (e->ffi_bit % 64)) : 0;
  const uint32_t words = e->out.words;
  bool grew = false;
  for (uint32_t word = 0; word < words; word++) {
    const uint64_t incoming = e->out.data[(size_t)callee * words + word];
    const uint64_t fresh = incoming & ~e->inner.data[(size_t)caller * words + word];
    if (fresh == 0) {
      continue;
    }
    e->inner.data[(size_t)caller * words + word] |= fresh;
    if (!keeps_own) {
      const uint64_t shown = (shields && word == ffi_word) ? (fresh & ~ffi_mask) : fresh;
      const uint64_t added = shown & ~e->out.data[(size_t)caller * words + word];
      if (added != 0) {
        e->out.data[(size_t)caller * words + word] |= added;
        grew = true;
      }
    }
  }
  return grew;
}

static void propagate(Effects *e, const Callers *callers, bool *indirect) {
  const uint32_t n = (uint32_t)e->nodes.len;
  uint32_t *work = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 1);
  bool *queued = MS_ARENA_NEW_ARRAY(e->arena, bool, (size_t)n + 1);
  uint32_t top = 0;
  for (uint32_t node = 0; node < n; node++) {
    if (e->nodes.ptr[node].indirect_call) {
      indirect[node] = true;
      work[top++] = node;
      queued[node] = true;
    }
  }
  while (top > 0) {
    const uint32_t callee = work[--top];
    queued[callee] = false;
    for (uint32_t at = callers->start[callee]; at < callers->start[callee + 1]; at++) {
      const uint32_t caller = callers->list[at];
      if (!indirect[caller]) {
        indirect[caller] = true;
        if (!queued[caller]) {
          queued[caller] = true;
          work[top++] = caller;
        }
      }
    }
  }
  if (e->name_count == 0) {
    return;
  }
  for (uint32_t node = 0; node < n; node++) {
    if (row_any(&e->declared, node)) {
      work[top++] = node;
      queued[node] = true;
    }
  }
  while (top > 0) {
    const uint32_t callee = work[--top];
    queued[callee] = false;
    for (uint32_t at = callers->start[callee]; at < callers->start[callee + 1]; at++) {
      const uint32_t caller = callers->list[at];
      if (pass_up(e, callee, caller) && !queued[caller]) {
        queued[caller] = true;
        work[top++] = caller;
      }
    }
  }
}

static bool effect_matches(MsSpan pattern, MsSpan effect) {
  if (ms_span_is_text(pattern, "*")) {
    return true;
  }
  if (ms_span_ends_with_text(pattern, ".*")) {
    const MsSpan prefix = ms_span_of(pattern.ptr, pattern.len - 2);
    return ms_span_starts_with(effect, prefix) && effect.len > prefix.len && effect.ptr[prefix.len] == '.';
  }
  if (ms_span_starts_with_text(pattern, "*.")) {
    const MsSpan suffix = ms_span_of(pattern.ptr + 2, pattern.len - 2);
    size_t dot = effect.len;
    while (dot > 0 && effect.ptr[dot - 1] != '.') {
      dot--;
    }
    return dot > 0 && ms_span_equal(ms_span_of(effect.ptr + dot, effect.len - dot), suffix);
  }
  return ms_span_equal(pattern, effect);
}

static bool permitted(const EffectScope *scope, MsSpan effect) {
  if (!scope->present) {
    return true;
  }
  for (uint32_t index = 0; index < scope->count; index++) {
    if (effect_matches(scope->patterns[index], effect)) {
      return true;
    }
  }
  return false;
}

static bool unpermitted(const ReachNode *node, MsSpan effect, bool *by_cap) {
  *by_cap = false;
  if (node->cap.present && !permitted(&node->cap, effect)) {
    *by_cap = true;
    return true;
  }
  if (!node->allow_fn.present && !node->allow_file.present) {
    return true;
  }
  return !(permitted(&node->allow_fn, effect) && permitted(&node->allow_file, effect));
}

static bool directly_reaches(const Effects *e, uint32_t node, uint32_t bit) {
  const ReachNode *callable = &e->nodes.ptr[node];
  for (uint32_t edge = 0; edge < callable->edge_count; edge++) {
    const uint32_t target = callable->edges[edge].callee;
    if (bits_has(&e->declared, target, bit) || (!e->nodes.ptr[target].project && bits_has(&e->out, target, bit))) {
      return true;
    }
  }
  return false;
}

static uint32_t slot_of_name(const Effects *e, MsSpan name) {
  uint32_t low = 0, high = e->name_count;
  while (low < high) {
    const uint32_t middle = low + (high - low) / 2;
    const int64_t order = ms_span_compare(e->names[middle], name);
    if (order == 0) {
      return middle;
    }
    if (order < 0) {
      low = middle + 1;
    } else {
      high = middle;
    }
  }
  return REACH_NONE;
}

static void resolve_effects(Effects *e, MsReach *reach) {
  const uint32_t count = (uint32_t)e->nodes.len;
  uint32_t *node_modules = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)count + 1);
  uint32_t *node_decls = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)count + 1);
  reach->node_count = count;
  reach->node_modules = node_modules;
  reach->node_decls = node_decls;
  reach->declared = MS_ARENA_NEW_ARRAY(e->arena, MsEffectNames, (size_t)count + 1);
  reach->permits = MS_ARENA_NEW_ARRAY(e->arena, MsEffectNames, (size_t)count + 1);
  reach->purity = MS_ARENA_NEW_ARRAY(e->arena, MsPurity, (size_t)count + 1);
  size_t total = 0;
  for (uint32_t node = 0; node < count; node++) {
    const ReachNode *r = &e->nodes.ptr[node];
    node_modules[node] = r->module;
    node_decls[node] = r->decl_node;
    total += r->declared_count;
    const EffectScope *scope = r->allow_fn.present ? &r->allow_fn : r->allow_file.present ? &r->allow_file : NULL;
    if (r->project && scope != NULL) {
      reach->permits[node] = (MsEffectNames){.names = scope->patterns, .count = scope->count};
    }
  }
  MsSpan *all = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, total + 1);
  size_t filled = 0;
  for (uint32_t node = 0; node < count; node++) {
    for (uint32_t at = 0; at < e->nodes.ptr[node].declared_count; at++) {
      all[filled++] = e->nodes.ptr[node].declared[at];
    }
  }
  ms_sort((uint8_t *)all, filled, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  size_t distinct = 0;
  for (size_t index = 0; index < filled; index++) {
    if (distinct == 0 || ms_span_compare(all[distinct - 1], all[index]) != 0) {
      all[distinct++] = all[index];
    }
  }
  e->names = all;
  e->name_count = (uint32_t)distinct;
  e->ffi_bit = REACH_NONE;
  for (uint32_t bit = 0; bit < e->name_count; bit++) {
    if (ms_span_is_text(e->names[bit], "ffi")) {
      e->ffi_bit = bit;
      break;
    }
  }
  const uint32_t words = (e->name_count + 63) / 64;
  e->declared = new_rows(e->arena, count, words);
  e->inner = new_rows(e->arena, count, words);
  e->out = new_rows(e->arena, count, words);
  for (uint32_t node = 0; node < count; node++) {
    for (uint32_t at = 0; at < e->nodes.ptr[node].declared_count; at++) {
      const uint32_t bit = slot_of_name(e, e->nodes.ptr[node].declared[at]);
      bits_set(&e->declared, node, bit);
      bits_set(&e->out, node, bit);
    }
  }
  const Callers callers = build_callers(e);
  bool *indirect = MS_ARENA_NEW_ARRAY(e->arena, bool, (size_t)count + 1);
  propagate(e, &callers, indirect);
  if (e->name_count > 0) {
    MsReachViolation *found = NULL;
    uint32_t vcount = 0, vcap = 0;
    for (uint32_t node = 0; node < count; node++) {
      uint32_t ntotal = 0;
      for (uint32_t bit = 0; bit < e->name_count; bit++) {
        ntotal += bits_has(&e->out, node, bit) ? 1u : 0u;
      }
      MsSpan *nnames = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, (size_t)ntotal + 1);
      uint32_t nfill = 0;
      for (uint32_t bit = 0; bit < e->name_count; bit++) {
        if (bits_has(&e->out, node, bit)) {
          nnames[nfill++] = e->names[bit];
        }
      }
      reach->declared[node] = (MsEffectNames){.names = nnames, .count = ntotal};
      const ReachNode *callable = &e->nodes.ptr[node];
      if (!callable->project) {
        continue;
      }
      for (uint32_t bit = 0; bit < e->name_count; bit++) {
        bool by_cap = false;
        if (callable->entry && (!ms_span_is_text(e->names[bit], "ffi") || !directly_reaches(e, node, bit))) {
          continue;
        }
        if (!bits_has(&e->inner, node, bit) || !unpermitted(callable, e->names[bit], &by_cap)) {
          continue;
        }
        if (vcount == vcap) {
          const uint32_t next_cap = vcap == 0 ? 8 : vcap * 2;
          MsReachViolation *grown = MS_ARENA_NEW_ARRAY(e->arena, MsReachViolation, next_cap);
          for (uint32_t index = 0; index < vcount; index++) {
            grown[index] = found[index];
          }
          found = grown;
          vcap = next_cap;
        }
        const uint32_t *path = NULL;
        const uint32_t length = reach_path(e, node, bit, &path);
        MsSpan *labels = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, length);
        for (uint32_t index = 0; index < length; index++) {
          labels[index] = e->nodes.ptr[path[index]].label;
        }
        const uint32_t first = length > 1 ? path[1] : node;
        MsPos pos = callable->pos;
        for (uint32_t edge = 0; edge < callable->edge_count; edge++) {
          if (callable->edges[edge].callee == first) {
            pos = callable->edges[edge].pos;
            break;
          }
        }
        found[vcount++] = (MsReachViolation){.file = callable->file,
                                             .pos = pos,
                                             .decl_pos = callable->pos,
                                             .effect = e->names[bit],
                                             .path = labels,
                                             .path_count = length,
                                             .package_cap = by_cap};
      }
    }
    reach->violations = found;
    reach->violation_count = vcount;
  }
  for (uint32_t node = 0; node < count; node++) {
    reach->purity[node] = reach->declared[node].count > 0 ? MS_PURITY_EFFECTFUL
                          : indirect[node]                ? MS_PURITY_AMBIENT_PURE
                                                          : MS_PURITY_PURE;
  }
}

MsReach ms_check_effects(const MsCheckProgram *program, MsArena *arena) {
  Effects e = {.program = program, .arena = arena};
  add_nodes(&e);
  collect_edges(&e);
  MsReach reach = {0};
  resolve_effects(&e, &reach);
  if (e.issues.len > 0) {
    MsEffectDirectiveIssue *copy = MS_ARENA_NEW_ARRAY(arena, MsEffectDirectiveIssue, e.issues.len);
    for (size_t i = 0; i < e.issues.len; i++) {
      copy[i] = e.issues.ptr[i];
    }
    reach.directive_issues = copy;
    reach.directive_issue_count = (uint32_t)e.issues.len;
  }
  for (uint32_t m = 0; m < program->modules.len; m++) {
    if (e.headers_loaded[m]) {
      ms_directives_free(&e.headers[m]);
    }
  }
  node_list_free(&e.nodes);
  node_index_free(&e.by_decl);
  default_map_free(&e.defaults);
  edge_list_free(&e.edges);
  issue_list_free(&e.issues);
  return reach;
}

uint32_t ms_reach_find(const MsReach *reach, uint32_t module, uint32_t decl_node) {
  for (uint32_t i = 0; i < reach->node_count; i++) {
    if (reach->node_modules[i] == module && reach->node_decls[i] == decl_node) {
      return i;
    }
  }
  return REACH_NONE;
}

void ms_effect_message(MsStrBuild *out, MsSpan label, const MsReachViolation *violation) {
  ms_strbuild_append_text(out, "`");
  ms_strbuild_append(out, label);
  ms_strbuild_append_text(out, "` reaches ");
  ms_strbuild_append(out, violation->effect);
  if (violation->path_count > 1) {
    ms_strbuild_append_text(out, ": ");
    for (uint32_t index = 0; index < violation->path_count; index++) {
      ms_strbuild_append_text(out, index == 0 ? "" : " -> ");
      ms_strbuild_append(out, violation->path[index]);
    }
  }
  if (violation->package_cap) {
    ms_strbuild_append_text(out, "; this package's ms.toml does not declare ");
    ms_strbuild_append(out, violation->effect);
    ms_strbuild_append_text(out, ", so add it under [effects] in the package manifest or remove the call");
    return;
  }
  ms_strbuild_append_text(out, "; permit it with `// ms: allow_effect ");
  ms_strbuild_append(out, violation->effect);
  ms_strbuild_append_text(out, "`, move the call to the caller, or take a capability parameter");
}
