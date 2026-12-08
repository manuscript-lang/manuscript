/* compiler/check/effects_scan.c: the effects scan over a checked program (see effects_scan.h). */
#include "compiler/check/effects_scan.h"

#include "base/message.h"
#include "compiler/check/dispatch_targets.h"
#include "compiler/check/effects_directives.h"
#include "compiler/check/properties.h"
#include "compiler/syntax/walk.h"

typedef struct Edge {
  uint32_t node;
  MsName callee;
  MsPos pos;
} Edge;

MS_LIST_DEFINE(EdgeList, edge_list, Edge)
MS_LIST_DEFINE(NodeList, node_list, MsReachNode)
MS_LIST_DEFINE(IssueList, issue_list, MsEffectDirectiveIssue)
MS_MAP_DEFINE(NodeIndex, node_index, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
MS_MAP_DEFINE(DefaultMap, default_map, uint64_t, const MsExpr *, ms_hash_u64_key, ms_equal_u64_key)

typedef struct NodeSource {
  uint32_t module;
  const MsFunc *func; /* a function or method with a body, or NULL for extern/type/const */
  const MsDecl *decl;
} NodeSource;

MS_LIST_DEFINE(SourceList, source_list, NodeSource)

typedef struct Scan {
  const MsCheckProgram *program;
  MsArena *arena;
  NodeList nodes;
  SourceList sources; /* by node index: the function or method whose body the node scans */
  NodeIndex by_decl;  /* (module, function or method node) -> node index */
  DefaultMap defaults; /* (module, default expr id) -> MsExpr * */
  EdgeList edges;
  IssueList issues;
  uint32_t module;
  uint32_t **line_starts; /* by module: its line offsets, built when the first declaration asks */
  uint32_t *line_counts;
  MsDirectives *headers; /* by module: file header directives, parsed once per module */
  bool *headers_loaded;
  uint32_t holder;    /* the node whose body is walked */
  bool use_override_pos;
  MsPos override_pos;
  uint32_t default_depth;
} Scan;

static uint64_t decl_key(uint32_t module, uint32_t node) {
  return ((uint64_t)module << 32) | node;
}

static MsPos edge_pos(const Scan *scan, MsPos pos) {
  return scan->use_override_pos ? scan->override_pos : pos;
}

/* The id of the callable declared by node `node` of module `module`. */
static MsName callable_id(const Scan *scan, uint32_t module, uint32_t node) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_printf(&text, "callable:%u:%u", module, node);
  const MsName id = ms_names_intern(scan->program->names, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return id;
}

static MsEffectScope scope_of(Scan *scan, const MsDirectives *directives) {
  MsEffectScope scope = {.present = directives->has_allow, .count = (uint32_t)directives->allow.len};
  MsSpan *copy = MS_ARENA_NEW_ARRAY(scan->arena, MsSpan, directives->allow.len + 1);
  for (size_t index = 0; index < directives->allow.len; index++) {
    copy[index] = directives->allow.ptr[index];
  }
  scope.patterns = copy;
  return scope;
}

static void add_issue(Scan *scan, MsName file, MsPos pos, MsSpan message) {
  issue_list_push(&scan->issues, (MsEffectDirectiveIssue){.file = file, .pos = pos, .message = message});
}

static void record_bad_directives(Scan *scan, MsName file, const MsDirectives *directives) {
  for (size_t i = 0; i < directives->bad.len; i++) {
    const MsDirectiveBad bad = directives->bad.ptr[i];
    const MsSpan msg = ms_message_format(scan->arena,
                                         "unknown or incomplete `// ms:` directive `%S`; use `// ms: allow_effect "
                                         "<pattern>` or `// ms: effect <name>`",
                                         bad.text);
    add_issue(scan, file, bad.pos, msg);
  }
}

static const MsDirectives *module_header(Scan *scan, uint32_t module) {
  if (!scan->headers_loaded[module]) {
    const MsModuleInfo *info = &scan->program->modules.ptr[module];
    scan->headers[module] = ms_directives_header(info->source);
    scan->headers_loaded[module] = true;
    if (ms_check_is_user_module(scan->program, module)) {
      record_bad_directives(scan, info->file, &scan->headers[module]);
    }
  }
  return &scan->headers[module];
}

static void validate_user_directives(Scan *scan, MsName file, MsPos decl_pos, const MsDirectives *above) {
  record_bad_directives(scan, file, above);
  for (size_t i = 0; i < above->declared.len; i++) {
    if (ms_span_starts_with_text(above->declared.ptr[i], "std.")) {
      const MsSpan msg = ms_message_format(scan->arena,
                                           "effect `%S` uses the reserved `std.` prefix; choose a project-specific "
                                           "name such as `db.write`",
                                           above->declared.ptr[i]);
      add_issue(scan, file, decl_pos, msg);
    }
  }
}

static void register_param_defaults(Scan *scan, uint32_t module, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    if (params.ptr[i]->def != NULL) {
      default_map_put(&scan->defaults, decl_key(module, params.ptr[i]->def->id), params.ptr[i]->def);
    }
  }
}

/* Whether an `extern fn` binds to a stdlib/compiler runtime intrinsic (`msrt_*` / `msstd_*`), not an external C ABI symbol. */
static bool is_runtime_intrinsic(const MsCheckProgram *program, uint32_t module, const MsDecl *decl) {
  if (decl->kind != MS_D_FN || !decl->u.fn.external || ms_check_is_user_module(program, module)) {
    return false;
  }
  const MsSpan link = ms_names_span(program->names, decl->u.fn.name);
  return ms_span_starts_with_text(link, "msrt_") || ms_span_starts_with_text(link, "msstd_");
}

/* True when `directives` includes a literal `ffi` permission (not `*` wildcard). */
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

/* Effective literal `ffi` permission across declaration and file-header scopes (AND semantics matching `unpermitted`). */
static bool effective_allows_literal_ffi(const MsDirectives *above, const MsDirectives *header) {
  return (!above->has_allow || allows_literal_ffi(above)) && (!header->has_allow || allows_literal_ffi(header)) &&
         (allows_literal_ffi(above) || allows_literal_ffi(header));
}

/* A callable of `module`: the function `decl`, or one method of the impl `decl` (`method` not NULL), whose display
 * name is `Receiver.method`. */
static void add_node(Scan *scan, uint32_t module, const MsDecl *decl, const MsMethod *method) {
  const MsModuleInfo *info = &scan->program->modules.ptr[module];
  const bool user_mod = ms_check_is_user_module(scan->program, module);
  const bool external_fn = method == NULL && decl->kind == MS_D_FN && decl->u.fn.external;
  const bool callable = (decl->kind == MS_D_FN && !external_fn) || method != NULL;
  const MsFunc *func = !callable ? NULL : method != NULL ? &method->func : &decl->u.fn;
  const MsPos at = method != NULL ? method->pos : decl->pos;
  const uint32_t node_id = method != NULL ? method->id : decl->id;
  if (scan->line_starts[module] == NULL) {
    scan->line_starts[module] = ms_line_starts(scan->arena, info->source, &scan->line_counts[module]);
  }
  MsDirectives above = ms_directives_above(info->source, scan->line_starts[module], scan->line_counts[module], at.line);
  const MsDirectives *header = module_header(scan, module);
  if (user_mod) {
    validate_user_directives(scan, info->file, at, &above);
  }
  uint32_t declared_count = (uint32_t)above.declared.len;
  MsSpan *declared = MS_ARENA_NEW_ARRAY(scan->arena, MsSpan, above.declared.len + 1);
  bool declares_ffi = false;
  for (size_t index = 0; index < above.declared.len; index++) {
    declared[index] = above.declared.ptr[index];
    declares_ffi = declares_ffi || ms_span_is_text(declared[index], "ffi");
  }
  if (external_fn && !is_runtime_intrinsic(scan->program, module, decl) && !declares_ffi) {
    declared[declared_count++] = ms_span_of_text("ffi");
    declares_ffi = true;
  }
  if (external_fn && declared_count == 0) {
    ms_directives_free(&above);
    return;
  }
  const MsSpan mod_id = ms_names_span(scan->program->names, info->id);
  const bool unshielded_std = ms_span_is_text(mod_id, "@std/c.ms") || ms_span_starts_with_text(mod_id, "@std/c/") ||
                              ms_span_starts_with_text(mod_id, "@std/internal/");
  const bool shields_ffi = !user_mod && !external_fn && !declares_ffi && ms_span_starts_with_text(mod_id, "@std/") &&
                           !unshielded_std && effective_allows_literal_ffi(&above, header);
  const MsName own_name = decl->kind == MS_D_FN ? decl->u.fn.name
                          : decl->kind == MS_D_TYPE ? decl->u.type.name
                          : decl->kind == MS_D_CONST ? decl->u.konst.name
                                                     : MS_NAME_EMPTY;
  MsSpan label = ms_names_span(scan->program->names, func != NULL ? func->name : own_name);
  if (method != NULL) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append(&text, ms_names_span(scan->program->names, decl->u.impl.receiver->name));
    ms_strbuild_append_byte(&text, '.');
    ms_strbuild_append(&text, label);
    label = ms_arena_copy(scan->arena, ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
  MsReachNode node = {.id = callable_id(scan, module, node_id),
                      .file = info->file,
                      .label = label,
                      .pos = at,
                      .module = module,
                      .decl_node = node_id,
                      .project = module < scan->program->user_modules,
                      .entry = !info->from_package && method == NULL && user_mod && !external_fn &&
                               ms_span_is_text(label, "main"),
                      .shields_ffi = shields_ffi,
                      .declared = declared,
                      .declared_count = declared_count,
                      .allow_fn = scope_of(scan, &above),
                      .allow_file = scope_of(scan, header),
                      .cap = {.present = info->from_package,
                              .patterns = info->package_effects,
                              .count = (uint32_t)info->package_effect_count}};
  node_index_put(&scan->by_decl, decl_key(module, node_id), (uint32_t)scan->nodes.len);
  node_list_push(&scan->nodes, node);
  source_list_push(&scan->sources, (NodeSource){.module = module, .func = func, .decl = decl});
  ms_directives_free(&above);
}

/* The functions come first, in program order; then the methods, user and external C declarations, types and constants. */
static void add_nodes(Scan *scan) {
  const size_t nmod = scan->program->modules.len;
  scan->line_starts = MS_ARENA_NEW_ARRAY(scan->arena, uint32_t *, nmod + 1);
  scan->line_counts = MS_ARENA_NEW_ARRAY(scan->arena, uint32_t, nmod + 1);
  scan->headers = MS_ARENA_NEW_ARRAY(scan->arena, MsDirectives, nmod + 1);
  scan->headers_loaded = MS_ARENA_NEW_ARRAY(scan->arena, bool, nmod + 1);
  for (uint32_t pass = 0; pass < 2; pass++) {
    for (uint32_t module = 0; module < scan->program->modules.len; module++) {
      const MsModule *tree = scan->program->modules.ptr[module].tree;
      for (uint32_t index = 0; index < tree->ndecls; index++) {
        const MsDecl *decl = tree->decls[index];
        if (pass == 0) {
          if (decl->kind == MS_D_FN) {
            register_param_defaults(scan, module, decl->u.fn.params);
            if (!decl->u.fn.external) {
              add_node(scan, module, decl, NULL);
            }
          } else if (decl->kind == MS_D_TYPE) {
            register_param_defaults(scan, module, decl->u.type.fields);
          } else if (decl->kind == MS_D_INTERFACE) {
            for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
              register_param_defaults(scan, module, decl->u.iface.methods.ptr[at]->func.params);
            }
          }
          continue;
        }
        if (decl->kind == MS_D_FN && decl->u.fn.external) {
          add_node(scan, module, decl, NULL);
        }
        if (decl->kind == MS_D_TYPE || decl->kind == MS_D_CONST) {
          add_node(scan, module, decl, NULL);
        }
        for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
          register_param_defaults(scan, module, decl->u.impl.methods.ptr[at]->func.params);
          if (!decl->u.impl.methods.ptr[at]->func.external) {
            add_node(scan, module, decl, decl->u.impl.methods.ptr[at]);
          }
        }
      }
    }
  }
}

/* A callable named by an expression of the walked body is an edge of the callable holding the body: a function or
 * a method, called or used as a value. A call's edge sits at the call, as its callee is visited after it. */
static void note_ref(Scan *scan, const MsRef *ref, MsPos pos) {
  if (ref == NULL || (ref->kind != MS_REF_FUNCTION && ref->kind != MS_REF_METHOD && ref->kind != MS_REF_TYPE &&
                      ref->kind != MS_REF_CONSTANT && ref->kind != MS_REF_NATIVE)) {
    return;
  }
  const uint32_t *target = node_index_get(&scan->by_decl, decl_key(ref->decl.module, ref->decl.node));
  if (target != NULL) {
    edge_list_push(&scan->edges,
                   (Edge){.node = scan->holder, .callee = scan->nodes.ptr[*target].id, .pos = edge_pos(scan, pos)});
  }
}

/* A method a view, instantiation, or implicit operation runs is an edge of the holder, at the expression. */
typedef struct Target {
  Scan *scan;
  MsPos pos;
} Target;

static void note_target(void *context, uint32_t module, uint32_t node) {
  Target *target = context;
  const uint32_t *found = node_index_get(&target->scan->by_decl, decl_key(module, node));
  if (found != NULL) {
    edge_list_push(&target->scan->edges, (Edge){.node = target->scan->holder,
                                                .callee = target->scan->nodes.ptr[*found].id,
                                                .pos = edge_pos(target->scan, target->pos)});
  }
}

static void note_target_user_only(void *context, uint32_t module, uint32_t node) {
  Target *target = context;
  if (!ms_check_is_user_module(target->scan->program, module)) {
    return;
  }
  note_target(context, module, node);
}

static void note_implicit_method(Scan *scan, MsTy ty, const char *method_name, MsPos pos, bool user_only) {
  if (ty == MS_TY_NONE) {
    return;
  }
  MsName name = MS_NAME_EMPTY;
  if (ms_names_find(scan->program->names, ms_span_of_text(method_name), &name)) {
    ms_check_method_targets(scan->program, ty, name, user_only ? note_target_user_only : note_target,
                            &(Target){scan, pos});
  }
}

static void visit_expr(void *context, const MsExpr *expr);
static void visit_stmt(void *context, const MsStmt *stmt);

static void walk_default_arg(Scan *scan, MsNodeRef def_ref, MsPos call_pos) {
  if (scan->default_depth >= 8) {
    return;
  }
  const MsExpr *const *found = default_map_get(&scan->defaults, decl_key(def_ref.module, def_ref.node));
  if (found == NULL || *found == NULL) {
    return;
  }
  const uint32_t saved_module = scan->module;
  const bool saved_override = scan->use_override_pos;
  const MsPos saved_pos = scan->override_pos;
  scan->module = def_ref.module;
  if (!scan->use_override_pos) {
    scan->use_override_pos = true;
    scan->override_pos = call_pos;
  }
  scan->default_depth++;
  const MsVisitor visitor = {.ctx = scan, .expr = visit_expr, .stmt = visit_stmt};
  ms_walk_expr(&visitor, *found);
  scan->default_depth--;
  scan->module = saved_module;
  scan->use_override_pos = saved_override;
  scan->override_pos = saved_pos;
}

static void visit_expr(void *context, const MsExpr *expr) {
  Scan *scan = context;
  const MsFacts *facts = &scan->program->modules.ptr[scan->module].facts;
  if (expr->id >= facts->node_count) {
    return;
  }
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(facts, expr->id);
    if (call != NULL) {
      note_ref(scan, &call->callee, expr->pos);
      ms_check_instantiation_targets(scan->program, call, note_target, &(Target){scan, expr->pos});
      if (call->callee.kind == MS_REF_OPERATION || call->callee.kind == MS_REF_LOCAL ||
          call->callee.kind == MS_REF_PARAM || call->callee.kind == MS_REF_FIELD ||
          call->callee.kind == MS_REF_NONE) {
        scan->nodes.ptr[scan->holder].indirect_call = true;
      }
      for (uint32_t a = 0; a < call->arg_count; a++) {
        if (call->args[a].source == MS_ARG_DEFAULT) {
          walk_default_arg(scan, call->args[a].node, expr->pos);
        }
      }
    }
  } else if (expr->kind == MS_E_BINARY) {
    if (expr->op == MS_B_EQ || expr->op == MS_B_NE) {
      note_implicit_method(scan, ms_facts_type(facts, expr->u.bin.left->id), "equals", expr->pos, false);
    } else if (expr->op == MS_B_LT || expr->op == MS_B_LE || expr->op == MS_B_GT || expr->op == MS_B_GE) {
      note_implicit_method(scan, ms_facts_type(facts, expr->u.bin.left->id), "compare", expr->pos, false);
    }
  } else if (expr->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL) {
        note_implicit_method(scan, ms_facts_type(facts, expr->u.text.ptr[i].expr->id), "to_string",
                             expr->u.text.ptr[i].expr->pos, false);
      }
    }
  }
  note_ref(scan, ms_facts_ref(facts, expr->id), expr->pos);
  const MsConversion *conversion = ms_facts_conversion(facts, expr->id);
  if (conversion != NULL && conversion->kind == MS_CONV_INTERFACE_VIEW) {
    ms_check_view_targets(scan->program, conversion, note_target, &(Target){scan, expr->pos});
  }
}

static void visit_stmt(void *context, const MsStmt *stmt) {
  Scan *scan = context;
  const MsFacts *facts = &scan->program->modules.ptr[scan->module].facts;
  if (stmt->kind == MS_S_FOR && stmt->u.each.iter != NULL && stmt->u.each.iter->id < facts->node_count) {
    note_implicit_method(scan, ms_facts_type(facts, stmt->u.each.iter->id), "next", stmt->pos, false);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL && stmt->u.bind.value->id < facts->node_count) {
    note_implicit_method(scan, ms_facts_type(facts, stmt->u.bind.value->id), "close", stmt->pos, true);
  }
}

static void collect_edges(Scan *scan) {
  const MsVisitor visitor = {.ctx = scan, .expr = visit_expr, .stmt = visit_stmt};
  for (uint32_t node = 0; node < scan->nodes.len; node++) {
    scan->holder = node;
    scan->module = scan->sources.ptr[node].module;
    const MsFunc *func = scan->sources.ptr[node].func;
    if (func != NULL) {
      /* Walk only the body: parameter defaults are charged to callers that omit them. */
      ms_walk_block(&visitor, func->body);
    } else if (scan->sources.ptr[node].decl->kind == MS_D_CONST) {
      ms_walk_expr(&visitor, scan->sources.ptr[node].decl->u.konst.value);
    }
  }
}

/* Gives each node its edges: the first reference to each callee, in source order. The walk visits a function's
 * body in one go, so the edges of a node are contiguous. */
static void attach_edges(Scan *scan) {
  size_t index = 0;
  while (index < scan->edges.len) {
    const uint32_t node = scan->edges.ptr[index].node;
    size_t end = index;
    while (end < scan->edges.len && scan->edges.ptr[end].node == node) {
      end++;
    }
    MsReachEdge *edges = MS_ARENA_NEW_ARRAY(scan->arena, MsReachEdge, end - index);
    uint32_t count = 0;
    for (size_t at = index; at < end; at++) {
      bool seen = false;
      for (uint32_t prior = 0; prior < count && !seen; prior++) {
        seen = edges[prior].callee == scan->edges.ptr[at].callee;
      }
      if (!seen) {
        edges[count++] = (MsReachEdge){.callee = scan->edges.ptr[at].callee, .pos = scan->edges.ptr[at].pos};
      }
    }
    scan->nodes.ptr[node].edges = edges;
    scan->nodes.ptr[node].edge_count = count;
    index = end;
  }
}

MsReach ms_check_effects(const MsCheckProgram *program, MsArena *arena) {
  Scan scan = {.program = program, .arena = arena};
  add_nodes(&scan);
  collect_edges(&scan);
  attach_edges(&scan);
  MsReach reach = ms_effects_resolve(scan.nodes.ptr, (uint32_t)scan.nodes.len, arena);
  if (scan.issues.len > 0) {
    MsEffectDirectiveIssue *copy = MS_ARENA_NEW_ARRAY(arena, MsEffectDirectiveIssue, scan.issues.len);
    for (size_t i = 0; i < scan.issues.len; i++) {
      copy[i] = scan.issues.ptr[i];
    }
    reach.directive_issues = copy;
    reach.directive_issue_count = (uint32_t)scan.issues.len;
  }
  for (uint32_t m = 0; m < program->modules.len; m++) {
    if (scan.headers_loaded[m]) {
      ms_directives_free(&scan.headers[m]);
    }
  }
  node_list_free(&scan.nodes);
  source_list_free(&scan.sources);
  node_index_free(&scan.by_decl);
  default_map_free(&scan.defaults);
  edge_list_free(&scan.edges);
  issue_list_free(&scan.issues);
  return reach;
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
