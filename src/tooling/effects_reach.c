/* tooling/effects_reach.c: callable graph scan and effect propagation for `ms check --only lint` and `ms inspect`. */
#include "tooling/effects_reach.h"

#include "base/chars.h"
#include "base/message.h"
#include "base/sort.h"
#include "compiler/check/program.h"
#include "compiler/check/methods.h"
#include "compiler/check/properties.h"
#include "compiler/project/effects.h"
#include "compiler/syntax/walk.h"

#define REACH_NONE UINT32_MAX

/* ---- callable graph scan ---- */

enum { HOOK_TO_STRING = 1, HOOK_TO_JSON = 2 };

typedef struct EffectScope { bool present; const MsSpan *patterns; uint32_t count; } EffectScope;
typedef struct ReachEdge { uint32_t callee; MsPos pos; bool implicit; } ReachEdge;
typedef struct ReachNode {
  MsName file; MsSpan label; MsPos pos;
  uint32_t module, decl_node, declared_count, edge_count;
  const MsFunc *func; const MsDecl *decl; const MsExpr *default_expr;
  bool project, entry, indirect_call, shields_ffi, is_cleanup;
  uint8_t generic_hooks;
  const MsSpan *declared;
  EffectScope allow_fn, allow_file, cap;
  const ReachEdge *edges;
} ReachNode;
typedef struct ScanEdge { uint32_t node, callee; MsPos pos; bool implicit; } ScanEdge;
typedef struct GenericCall {
  uint32_t caller, callee;
  const MsTy *type_args;
  uint32_t type_arg_count;
  MsPos pos;
  bool has_var;
} GenericCall;
typedef struct BitRows { uint64_t *data; uint32_t words; } BitRows;

MS_LIST_DEFINE(NodeList, node_list, ReachNode)
MS_LIST_DEFINE(EdgeList, edge_list, ScanEdge)
MS_LIST_DEFINE(GenericCallList, generic_call_list, GenericCall)
MS_LIST_DEFINE(IssueList, issue_list, MsEffectDirectiveIssue)
MS_MAP_DEFINE(NodeIndex, node_index, uint64_t, uint32_t, ms_hash_u64_key, ms_equal_u64_key)
MS_MAP_DEFINE(DefaultMap, default_map, uint64_t, const MsExpr *, ms_hash_u64_key, ms_equal_u64_key)

typedef struct Effects {
  const MsCheckProgram *program; MsArena *arena;
  NodeList nodes; NodeIndex by_decl, cleanup_by_decl; DefaultMap defaults; EdgeList edges; GenericCallList generic_calls; IssueList issues;
  uint32_t module, **line_starts, *line_counts, holder, default_depth, name_count, ffi_bit;
  MsDirectives *headers; bool *headers_loaded, use_override_pos, has_json_stringify, has_test_repr; MsPos override_pos;
  uint64_t json_stringify_key, test_repr_key;
  const MsSpan *names;
  BitRows declared, inner, out;
  MsName equals, compare, to_string, to_json, clone, next, hash, json_stringify, test_repr;
  MsName add, subtract, multiply, divide, remainder, negate; /* methods syntax calls; MS_NAME_EMPTY when absent */
} Effects;

static uint64_t decl_key(uint32_t module, uint32_t node) { return ((uint64_t)module << 32) | node; }

static EffectScope scope_of(Effects *e, const MsDirectives *d) {
  MsSpan *copy = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, d->allow.len + 1);
  for (size_t i = 0; i < d->allow.len; i++) copy[i] = d->allow.ptr[i];
  return (EffectScope){.present = d->has_allow, .patterns = copy, .count = (uint32_t)d->allow.len};
}

static void record_bad_directives(Effects *e, MsName file, const MsDirectives *d) {
  for (size_t i = 0; i < d->bad.len; i++) {
    const MsSpan msg = ms_message_format(e->arena,
                                         "unknown or incomplete `// ms:` directive `%S`; use `// ms: allow_effect <pattern>` or `// ms: effect <name>`",
                                         d->bad.ptr[i].text);
    issue_list_push(&e->issues, (MsEffectDirectiveIssue){.file = file, .pos = d->bad.ptr[i].pos, .message = msg});
  }
}

static void record_unknown_std_allows(Effects *e, MsName file, MsPos pos, const MsDirectives *d) {
  for (size_t i = 0; i < d->allow.len; i++) {
    if (!ms_effect_std_pattern_known(d->allow.ptr[i])) {
      const MsSpan msg = ms_message_format(e->arena, "unknown standard-library effect pattern `%S`; check the spelling under `std.`",
                                           d->allow.ptr[i]);
      issue_list_push(&e->issues, (MsEffectDirectiveIssue){.file = file, .pos = pos, .message = msg});
    }
  }
}

static const MsDirectives *module_header(Effects *e, uint32_t module) {
  if (!e->headers_loaded[module]) {
    const MsModuleInfo *info = &e->program->modules.ptr[module];
    e->headers[module] = ms_directives_header(info->source);
    e->headers_loaded[module] = true;
    if (ms_check_is_user_module(e->program, module)) {
      record_bad_directives(e, info->file, &e->headers[module]);
      const MsPos top = {.offset = 0, .line = 1, .column = 1};
      record_unknown_std_allows(e, info->file, top, &e->headers[module]);
      for (size_t i = 0; i < e->headers[module].declared.len; i++) {
        const MsSpan msg = ms_message_format(e->arena, "`// ms: effect %S` belongs above a function, not in a file header",
                                             e->headers[module].declared.ptr[i]);
        issue_list_push(&e->issues, (MsEffectDirectiveIssue){.file = info->file, .pos = top, .message = msg});
      }
    }
  }
  return &e->headers[module];
}

static bool allows_literal_ffi(const MsDirectives *d) {
  if (!d->has_allow) return false;
  for (size_t i = 0; i < d->allow.len; i++) if (ms_span_is_text(d->allow.ptr[i], "ffi")) return true;
  return false;
}

static bool is_runtime_intrinsic(const MsCheckProgram *program, uint32_t module, const MsDecl *decl) {
  if (decl->kind != MS_D_FN || !decl->u.fn.external || ms_check_is_user_module(program, module)) return false;
  const MsSpan link = ms_names_span(program->names, decl->u.fn.name);
  return ms_span_starts_with_text(link, "msrt_") || ms_span_starts_with_text(link, "msstd_");
}

static void add_node(Effects *e, uint32_t module, const MsDecl *decl, const MsMethod *method) {
  const MsModuleInfo *info = &e->program->modules.ptr[module];
  const bool user_mod = ms_check_is_user_module(e->program, module);
  const bool external_fn = method == NULL && decl->kind == MS_D_FN && decl->u.fn.external;
  const MsFunc *func = (decl->kind == MS_D_FN && !external_fn) || method != NULL ? (method != NULL ? &method->func : &decl->u.fn) : NULL;
  const MsPos at = method != NULL ? method->pos : decl->pos;
  const uint32_t node_id = method != NULL ? method->id : decl->id;
  if (e->line_starts[module] == NULL) e->line_starts[module] = ms_line_starts(e->arena, info->source, &e->line_counts[module]);
  MsDirectives above = ms_directives_above(info->source, e->line_starts[module], e->line_counts[module], at.line);
  const MsDirectives *header = module_header(e, module);
  if (user_mod) {
    record_bad_directives(e, info->file, &above);
    record_unknown_std_allows(e, info->file, at, &above);
    for (size_t i = 0; i < above.declared.len; i++) {
      if (ms_span_starts_with_text(above.declared.ptr[i], "std.")) {
        const MsSpan msg = ms_message_format(e->arena, "effect `%S` uses the reserved `std.` prefix; choose a project-specific name such as `db.write`",
                                             above.declared.ptr[i]);
        issue_list_push(&e->issues, (MsEffectDirectiveIssue){.file = info->file, .pos = at, .message = msg});
      }
    }
  }
  uint32_t declared_count = (uint32_t)above.declared.len;
  MsSpan *declared = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, above.declared.len + 1);
  bool declares_ffi = false;
  for (size_t i = 0; i < above.declared.len; i++) {
    declared[i] = above.declared.ptr[i];
    declares_ffi = declares_ffi || ms_span_is_text(declared[i], "ffi");
  }
  if (external_fn && !is_runtime_intrinsic(e->program, module, decl) && !declares_ffi) {
    declared[declared_count++] = ms_span_of_text("ffi");
    declares_ffi = true;
  }
  if (external_fn && declared_count == 0) { ms_directives_free(&above); return; }
  const MsSpan mod_id = ms_names_span(e->program->names, info->id);
  const bool unshielded = ms_span_is_text(mod_id, "@std/c.ms") || ms_span_starts_with_text(mod_id, "@std/c/") || ms_span_starts_with_text(mod_id, "@std/internal/");
  const bool lit_ffi = (!above.has_allow || allows_literal_ffi(&above)) && (!header->has_allow || allows_literal_ffi(header)) &&
                       (allows_literal_ffi(&above) || allows_literal_ffi(header));
  const bool shields_ffi = !user_mod && !external_fn && !declares_ffi && ms_span_starts_with_text(mod_id, "@std/") && !unshielded && lit_ffi;
  const MsName own_name = decl->kind == MS_D_FN ? decl->u.fn.name : decl->kind == MS_D_TYPE ? decl->u.type.name : decl->kind == MS_D_ENUM ? decl->u.enumeration.name : decl->kind == MS_D_CONST ? decl->u.konst.name : MS_NAME_EMPTY;
  MsSpan label = ms_names_span(e->program->names, func != NULL ? func->name : own_name);
  if (method != NULL) {
    MsStrBuild text = ms_strbuild_new();
    const MsName owner = decl->kind == MS_D_INTERFACE ? decl->u.iface.name : decl->u.impl.receiver->name;
    ms_strbuild_append(&text, ms_names_span(e->program->names, owner));
    ms_strbuild_append_byte(&text, '.');
    ms_strbuild_append(&text, label);
    label = ms_arena_copy(e->arena, ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
  node_index_put(&e->by_decl, decl_key(module, node_id), (uint32_t)e->nodes.len);
  node_list_push(&e->nodes, (ReachNode){
      .file = info->file, .label = label, .pos = at, .module = module, .decl_node = node_id,
      .func = func, .decl = decl, .project = module < e->program->user_modules,
      .entry = !info->from_dependency && method == NULL && user_mod && !external_fn && ms_span_is_text(label, "main"),
      .shields_ffi = shields_ffi, .declared = declared, .declared_count = declared_count,
      .allow_fn = scope_of(e, &above), .allow_file = scope_of(e, header),
      .cap = {.present = info->has_package_cap, .patterns = info->package_effects, .count = (uint32_t)info->package_effect_count}});
  if (method == NULL && (decl->kind == MS_D_TYPE || decl->kind == MS_D_ENUM)) {
    node_index_put(&e->cleanup_by_decl, decl_key(module, node_id), (uint32_t)e->nodes.len);
    node_list_push(&e->nodes, (ReachNode){
        .file = info->file, .label = label, .pos = at, .module = module, .decl_node = REACH_NONE,
        .decl = decl, .project = module < e->program->user_modules, .shields_ffi = shields_ffi, .is_cleanup = true});
  }
  ms_directives_free(&above);
}

static void add_default_node(Effects *e, uint32_t module, const MsDecl *decl, const MsMethod *method, const MsExpr *def) {
  if (def == NULL || module >= e->program->user_modules) return;
  const MsModuleInfo *info = &e->program->modules.ptr[module];
  if (!info->has_package_cap) return;
  const MsPos at = method != NULL ? method->pos : decl->pos;
  const MsName own_name = decl->kind == MS_D_FN ? decl->u.fn.name : decl->kind == MS_D_TYPE ? decl->u.type.name
                        : decl->kind == MS_D_INTERFACE ? decl->u.iface.name : MS_NAME_EMPTY;
  MsSpan label = ms_names_span(e->program->names, method != NULL ? method->func.name : own_name);
  if (method != NULL) {
    const MsName owner = decl->kind == MS_D_IMPL ? decl->u.impl.receiver->name : decl->u.iface.name;
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append(&text, ms_names_span(e->program->names, owner));
    ms_strbuild_append_byte(&text, '.');
    ms_strbuild_append(&text, label);
    label = ms_arena_copy(e->arena, ms_strbuild_span(&text));
    ms_strbuild_free(&text);
  }
  node_list_push(&e->nodes, (ReachNode){
      .file = info->file, .label = label, .pos = at, .module = module, .decl_node = REACH_NONE,
      .decl = decl, .default_expr = def, .project = true,
      .cap = {.present = true, .patterns = info->package_effects, .count = (uint32_t)info->package_effect_count}});
}

static void register_param_defaults(Effects *e, uint32_t module, const MsDecl *decl, const MsMethod *method, MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) {
    if (params.ptr[i]->def != NULL) {
      default_map_put(&e->defaults, decl_key(module, params.ptr[i]->def->id), params.ptr[i]->def);
      add_default_node(e, module, decl, method, params.ptr[i]->def);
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
    for (uint32_t m = 0; m < e->program->modules.len; m++) {
      const MsModule *tree = e->program->modules.ptr[m].tree;
      for (uint32_t i = 0; i < tree->ndecls; i++) {
        const MsDecl *d = tree->decls[i];
        if (pass == 0) {
          if (d->kind == MS_D_FN) {
            register_param_defaults(e, m, d, NULL, d->u.fn.params);
            if (!d->u.fn.external) add_node(e, m, d, NULL);
            else if (!ms_check_is_user_module(e->program, m)) {
              if (e->json_stringify != MS_NAME_EMPTY && d->u.fn.name == e->json_stringify) {
                e->json_stringify_key = decl_key(m, d->id);
                e->has_json_stringify = true;
              } else if (e->test_repr != MS_NAME_EMPTY && d->u.fn.name == e->test_repr) {
                e->test_repr_key = decl_key(m, d->id);
                e->has_test_repr = true;
              }
            }
          } else if (d->kind == MS_D_TYPE) register_param_defaults(e, m, d, NULL, d->u.type.fields);
          else if (d->kind == MS_D_INTERFACE) for (uint32_t at = 0; at < d->u.iface.methods.len; at++) register_param_defaults(e, m, d, d->u.iface.methods.ptr[at], d->u.iface.methods.ptr[at]->func.params);
          continue;
        }
        if ((d->kind == MS_D_FN && d->u.fn.external) || d->kind == MS_D_TYPE || d->kind == MS_D_ENUM || d->kind == MS_D_CONST) add_node(e, m, d, NULL);
        for (uint32_t at = 0; d->kind == MS_D_INTERFACE && at < d->u.iface.methods.len; at++) {
          const MsMethod *im = d->u.iface.methods.ptr[at];
          if (!im->func.external && im->func.body.len > 0) add_node(e, m, d, im);
        }
        for (uint32_t at = 0; d->kind == MS_D_IMPL && at < d->u.impl.methods.len; at++) {
          register_param_defaults(e, m, d, d->u.impl.methods.ptr[at], d->u.impl.methods.ptr[at]->func.params);
          if (!d->u.impl.methods.ptr[at]->func.external) add_node(e, m, d, d->u.impl.methods.ptr[at]);
        }
      }
    }
  }
}

typedef struct Target { Effects *e; MsPos pos; bool implicit; } Target;
static void note_target(void *ctx, uint32_t module, uint32_t node) {
  Target *t = ctx;
  const uint32_t *found = node_index_get(&t->e->by_decl, decl_key(module, node));
  if (found != NULL && (!t->implicit || *found != t->e->holder)) {
    edge_list_push(&t->e->edges, (ScanEdge){.node = t->e->holder, .callee = *found, .pos = t->e->use_override_pos ? t->e->override_pos : t->pos, .implicit = t->implicit});
  }
}
static void note_cleanup_target(void *ctx, uint32_t module, uint32_t node) {
  Target *t = ctx;
  const uint64_t key = decl_key(module, node);
  const uint32_t *found = node_index_get(&t->e->cleanup_by_decl, key);
  if (found == NULL) found = node_index_get(&t->e->by_decl, key);
  if (found != NULL && (!t->implicit || *found != t->e->holder)) {
    edge_list_push(&t->e->edges, (ScanEdge){.node = t->e->holder, .callee = *found, .pos = t->e->use_override_pos ? t->e->override_pos : t->pos, .implicit = t->implicit});
  }
}
static void note_generic_view_target(void *ctx, uint32_t module, uint32_t node) {
  note_cleanup_target(ctx, module, node);
  Target *t = ctx;
  const uint32_t *found = node_index_get(&t->e->by_decl, decl_key(module, node));
  if (found != NULL && *found != t->e->holder) {
    generic_call_list_push(&t->e->generic_calls,
                           (GenericCall){.caller = t->e->holder, .callee = *found, .pos = t->pos, .has_var = true});
  }
}
static MsName implicit_name(const Effects *e, const char *method_name) {
  MsName name = MS_NAME_EMPTY;
  return ms_names_find(e->program->names, ms_span_of_text(method_name), &name) ? name : MS_NAME_EMPTY;
}
static void note_implicit_method(Effects *e, MsTy ty, MsName name, MsPos pos) {
  if (ty != MS_TY_NONE && name != MS_NAME_EMPTY) {
    ms_check_method_targets(e->program, ty, name, note_target, &(Target){e, pos, false});
  }
}
static bool note_structural_method(Effects *e, MsTy ty, MsName name, MsPos pos) {
  if (ty == MS_TY_NONE || name == MS_NAME_EMPTY) return false;
  return ms_check_structural_method_targets(e->program, ty, name, note_target, &(Target){e, pos, false});
}
static void note_implicit_cleanup(Effects *e, MsTy ty, MsPos pos) {
  if (ty != MS_TY_NONE) ms_check_cleanup_targets(e->program, ty, note_cleanup_target, &(Target){e, pos, true});
}
static bool is_owned_temp(const MsExpr *expr) {
  if (expr == NULL) return false;
  return expr->kind == MS_E_CALL || expr->kind == MS_E_LIST || expr->kind == MS_E_MAP || expr->kind == MS_E_MATCH ||
         (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY);
}
static MsName binary_hook_name(const Effects *e, MsBinaryOp op) {
  switch (op) {
    case MS_B_EQ: case MS_B_NE: return e->equals;
    case MS_B_LT: case MS_B_LE: case MS_B_GT: case MS_B_GE: return e->compare;
    case MS_B_ADD: return e->add;
    case MS_B_SUB: return e->subtract;
    case MS_B_MUL: return e->multiply;
    case MS_B_DIV: return e->divide;
    case MS_B_REM: return e->remainder;
    default: return MS_NAME_EMPTY;
  }
}
static void note_map_key_hooks(Effects *e, MsTy map_ty, MsPos pos) {
  if (map_ty == MS_TY_NONE) return;
  const MsTy raw = ms_ty_unref(&e->program->types, map_ty);
  if (ms_ty_is(&e->program->types, raw, MS_BUILTIN_Map) && ms_ty_arg_count(&e->program->types, raw) >= 1) {
    const MsTy key_ty = ms_ty_args(&e->program->types, raw)[0];
    note_structural_method(e, key_ty, e->hash, pos);
    note_structural_method(e, key_ty, e->equals, pos);
  }
}

static void visit_expr(void *ctx, const MsExpr *expr);
static void visit_stmt(void *ctx, const MsStmt *stmt);

static void walk_default_arg(Effects *e, MsNodeRef def_ref, MsPos call_pos) {
  if (e->default_depth >= 8) return;
  const MsExpr *const *found = default_map_get(&e->defaults, decl_key(def_ref.module, def_ref.node));
  if (found == NULL || *found == NULL) return;
  const uint32_t saved_mod = e->module;
  const bool saved_ovr = e->use_override_pos;
  const MsPos saved_pos = e->override_pos;
  e->module = def_ref.module;
  if (!e->use_override_pos) { e->use_override_pos = true; e->override_pos = call_pos; }
  e->default_depth++;
  ms_walk_expr(&(MsVisitor){.ctx = e, .expr = visit_expr, .stmt = visit_stmt}, *found);
  e->default_depth--;
  e->module = saved_mod;
  e->use_override_pos = saved_ovr;
  e->override_pos = saved_pos;
}

static void visit_expr(void *ctx, const MsExpr *expr) {
  Effects *e = ctx;
  const MsFacts *facts = &e->program->modules.ptr[e->module].facts;
  if (expr->id >= facts->node_count) return;
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(facts, expr->id);
    if (call != NULL) {
      const MsRef *cr = &call->callee;
      if (cr->kind == MS_REF_FUNCTION || cr->kind == MS_REF_METHOD || cr->kind == MS_REF_TYPE || cr->kind == MS_REF_CONSTANT || cr->kind == MS_REF_NATIVE) {
        note_target(&(Target){e, expr->pos, false}, cr->decl.module, cr->decl.node);
      }
      if (cr->kind == MS_REF_NATIVE) {
        const uint64_t key = decl_key(cr->decl.module, cr->decl.node);
        if (e->has_json_stringify && key == e->json_stringify_key) e->nodes.ptr[e->holder].generic_hooks |= HOOK_TO_JSON;
        if (e->has_test_repr && key == e->test_repr_key) e->nodes.ptr[e->holder].generic_hooks |= HOOK_TO_STRING;
      }
      if (cr->kind == MS_REF_FUNCTION || cr->kind == MS_REF_METHOD) {
        const uint32_t *callee = node_index_get(&e->by_decl, decl_key(cr->decl.module, cr->decl.node));
        if (callee != NULL) {
          const MsPos call_pos = e->use_override_pos ? e->override_pos : expr->pos;
          if (call->type_arg_count > 0) {
            bool has_var = false;
            for (uint32_t a = 0; a < call->type_arg_count && !has_var; a++) {
              has_var = call->type_args[a] != MS_TY_NONE && ms_ty_has_variable(&e->program->types, call->type_args[a]);
            }
            generic_call_list_push(&e->generic_calls,
                                   (GenericCall){.caller = e->holder, .callee = *callee, .type_args = call->type_args,
                                                 .type_arg_count = call->type_arg_count, .pos = call_pos, .has_var = has_var});
          }
          if (cr->kind == MS_REF_METHOD && cr->owner != MS_TY_NONE) {
            const MsTy raw_owner = ms_ty_unref(&e->program->types, cr->owner);
            const size_t recv_count = ms_ty_arg_count(&e->program->types, raw_owner);
            if (recv_count > 0) {
              const MsTy *recv_args = ms_ty_args(&e->program->types, raw_owner);
              bool has_var = false;
              for (size_t a = 0; a < recv_count && !has_var; a++) {
                has_var = recv_args[a] != MS_TY_NONE && ms_ty_has_variable(&e->program->types, recv_args[a]);
              }
              generic_call_list_push(&e->generic_calls,
                                     (GenericCall){.caller = e->holder, .callee = *callee, .type_args = recv_args,
                                                   .type_arg_count = (uint32_t)recv_count, .pos = call_pos, .has_var = has_var});
            }
          }
        }
      }
      ms_check_instantiation_targets(e->program, call, note_cleanup_target, &(Target){e, expr->pos, false});
      if ((cr->kind == MS_REF_NATIVE || cr->kind == MS_REF_OPERATION) && expr->u.call.callee->kind == MS_E_MEMBER &&
          expr->u.call.callee->u.member.left != NULL && expr->u.call.callee->u.member.left->id < facts->node_count) {
        const MsName mname = expr->u.call.callee->u.member.name;
        const MsTy raw_recv = ms_ty_unref(&e->program->types, ms_facts_type(facts, expr->u.call.callee->u.member.left->id));
        if (mname == e->to_string) {
          if (note_structural_method(e, raw_recv, e->to_string, expr->pos)) e->nodes.ptr[e->holder].generic_hooks |= HOOK_TO_STRING;
        } else if (mname == e->equals || mname == e->hash || mname == e->clone) {
          (void)note_structural_method(e, raw_recv, mname, expr->pos);
        } else if (mname == e->compare) {
          note_implicit_method(e, raw_recv, mname, expr->pos);
        }
      }
      if (cr->kind == MS_REF_OPERATION || cr->kind == MS_REF_LOCAL || cr->kind == MS_REF_PARAM || cr->kind == MS_REF_FIELD || cr->kind == MS_REF_NONE) {
        e->nodes.ptr[e->holder].indirect_call = true;
      }
      if (cr->kind == MS_REF_METHOD && expr->u.call.callee->kind == MS_E_MEMBER && is_owned_temp(expr->u.call.callee->u.member.left)) {
        const MsMethodEntry *me = ms_check_method_at(e->program, cr->decl.module, cr->decl.node);
        if (me == NULL || !me->source->consuming) note_implicit_cleanup(e, ms_facts_type(facts, expr->u.call.callee->u.member.left->id), expr->pos);
      }
      for (uint32_t a = 0; a < call->arg_count; a++) {
        if (call->args[a].source == MS_ARG_DEFAULT) walk_default_arg(e, call->args[a].node, expr->pos);
        else if (call->args[a].source == MS_ARG_WRITTEN && !call->constructor && (call->args[a].flags & MS_PARAM_MOVE) == 0 &&
                 call->args[a].node.module == e->module) {
          for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
            const MsExpr *arg_val = expr->u.call.args.ptr[i].value;
            if (arg_val != NULL && arg_val->id == call->args[a].node.node && is_owned_temp(arg_val)) {
              note_implicit_cleanup(e, ms_facts_type(facts, arg_val->id), expr->pos);
              break;
            }
          }
        }
      }
    }
  } else if (expr->kind == MS_E_MEMBER) {
    const MsRef *mref = ms_facts_ref(facts, expr->id);
    if ((mref == NULL || mref->kind != MS_REF_METHOD) && is_owned_temp(expr->u.member.left)) {
      note_implicit_cleanup(e, ms_facts_type(facts, expr->u.member.left->id), expr->pos);
    }
  } else if (expr->kind == MS_E_MATCH) {
    if (is_owned_temp(expr->u.match.scrutinee)) note_implicit_cleanup(e, ms_facts_type(facts, expr->u.match.scrutinee->id), expr->pos);
  } else if (expr->kind == MS_E_LAMBDA) {
    for (uint32_t p = 0; p < expr->u.lambda.params.len; p++) {
      const MsParam *param = expr->u.lambda.params.ptr[p];
      if (param->moving && param->id < facts->node_count) note_implicit_cleanup(e, ms_facts_type(facts, param->id), param->pos);
    }
  } else if (expr->kind == MS_E_MAP) {
    note_map_key_hooks(e, ms_facts_type(facts, expr->id), expr->pos);
  } else if (expr->kind == MS_E_UNARY) {
    if (expr->op == MS_U_NEG && expr->u.bin.left->id < facts->node_count) {
      note_implicit_method(e, ms_facts_type(facts, expr->u.bin.left->id), e->negate, expr->pos);
    }
    if (expr->op != MS_U_TRY && is_owned_temp(expr->u.bin.left)) note_implicit_cleanup(e, ms_facts_type(facts, expr->u.bin.left->id), expr->pos);
  } else if (expr->kind == MS_E_BINARY) {
    if (expr->u.bin.left->id < facts->node_count) {
      const MsTy lty = ms_facts_type(facts, expr->u.bin.left->id);
      if (expr->op == MS_B_EQ || expr->op == MS_B_NE) (void)note_structural_method(e, lty, e->equals, expr->pos);
      else note_implicit_method(e, lty, binary_hook_name(e, (MsBinaryOp)expr->op), expr->pos);
    }
    if (is_owned_temp(expr->u.bin.left)) note_implicit_cleanup(e, ms_facts_type(facts, expr->u.bin.left->id), expr->pos);
    if (is_owned_temp(expr->u.bin.right)) note_implicit_cleanup(e, ms_facts_type(facts, expr->u.bin.right->id), expr->pos);
  } else if (expr->kind == MS_E_TEXT) {
    for (uint32_t i = 0; i < expr->u.text.len; i++) {
      if (expr->u.text.ptr[i].expr != NULL && expr->u.text.ptr[i].expr->id < facts->node_count) {
        const MsTy part_ty = ms_facts_type(facts, expr->u.text.ptr[i].expr->id);
        const MsTy raw_part = ms_ty_unref(&e->program->types, part_ty);
        if (note_structural_method(e, raw_part, e->to_string, expr->u.text.ptr[i].expr->pos)) {
          e->nodes.ptr[e->holder].generic_hooks |= HOOK_TO_STRING;
        }
        if (is_owned_temp(expr->u.text.ptr[i].expr)) note_implicit_cleanup(e, part_ty, expr->u.text.ptr[i].expr->pos);
      }
    }
  } else {
    MsExpr *idx_left = NULL, *idx_key = NULL;
    if (ms_expr_index(expr, &idx_left, &idx_key)) {
      if (idx_left != NULL && idx_left->id < facts->node_count) note_map_key_hooks(e, ms_facts_type(facts, idx_left->id), expr->pos);
      if (is_owned_temp(idx_left)) note_implicit_cleanup(e, ms_facts_type(facts, idx_left->id), expr->pos);
      if (is_owned_temp(idx_key)) note_implicit_cleanup(e, ms_facts_type(facts, idx_key->id), expr->pos);
    }
  }
  const MsRef *ref = ms_facts_ref(facts, expr->id);
  if (ref != NULL && (ref->kind == MS_REF_FUNCTION || ref->kind == MS_REF_METHOD || ref->kind == MS_REF_TYPE || ref->kind == MS_REF_CONSTANT || ref->kind == MS_REF_NATIVE)) {
    note_target(&(Target){e, expr->pos, false}, ref->decl.module, ref->decl.node);
  }
  const MsConversion *conv = ms_facts_conversion(facts, expr->id);
  if (conv != NULL && conv->kind == MS_CONV_INTERFACE_VIEW) {
    const bool has_var = ms_ty_has_variable(&e->program->types, conv->from);
    const MsTargetFn view_cb = has_var ? note_generic_view_target : note_cleanup_target;
    ms_check_view_targets(e->program, conv, view_cb, &(Target){e, expr->pos, false});
    if (has_var && note_structural_method(e, conv->from, e->to_string, expr->pos)) {
      e->nodes.ptr[e->holder].generic_hooks |= HOOK_TO_STRING;
    }
  }
}

static void visit_stmt(void *ctx, const MsStmt *stmt) {
  Effects *e = ctx;
  const MsFacts *facts = &e->program->modules.ptr[e->module].facts;
  if (stmt->kind == MS_S_FOR && stmt->u.each.iter != NULL && stmt->u.each.iter->id < facts->node_count) {
    const MsTy iter_ty = ms_facts_type(facts, stmt->u.each.iter->id);
    note_implicit_method(e, iter_ty, e->next, stmt->pos);
    ms_check_iter_targets(e->program, iter_ty, note_target, &(Target){e, stmt->pos, false}, note_cleanup_target, &(Target){e, stmt->pos, true});
    if (stmt->id < facts->node_count) note_implicit_cleanup(e, ms_facts_type(facts, stmt->id), stmt->pos);
    if (is_owned_temp(stmt->u.each.iter)) note_implicit_cleanup(e, iter_ty, stmt->pos);
  } else if (stmt->kind == MS_S_BIND && stmt->u.bind.value != NULL && stmt->u.bind.value->id < facts->node_count) {
    note_implicit_cleanup(e, ms_facts_type(facts, stmt->u.bind.value->id), stmt->pos);
  } else if (stmt->kind == MS_S_CALL && stmt->u.expr != NULL && stmt->u.expr->id < facts->node_count) {
    note_implicit_cleanup(e, ms_facts_type(facts, stmt->u.expr->id), stmt->pos);
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.cond != NULL && stmt->u.branch.cond->id < facts->node_count) {
    note_implicit_cleanup(e, ms_facts_type(facts, stmt->u.branch.cond->id), stmt->pos);
  } else if (stmt->kind == MS_S_ASSIGN) {
    if (stmt->u.assign.target != NULL && stmt->u.assign.target->id < facts->node_count) {
      if (stmt->u.assign.has_compound) {
        note_implicit_method(e, ms_facts_type(facts, stmt->u.assign.target->id),
                             binary_hook_name(e, (MsBinaryOp)stmt->u.assign.compound), stmt->pos);
      }
      note_implicit_cleanup(e, ms_facts_type(facts, stmt->u.assign.target->id), stmt->pos);
    }
    if (stmt->u.assign.value != NULL && stmt->u.assign.value->id < facts->node_count) {
      note_implicit_cleanup(e, ms_facts_type(facts, stmt->u.assign.value->id), stmt->pos);
    }
  }
}

/* ---- propagation & violation search ---- */

static inline bool bits_has(const BitRows *r, uint32_t row, uint32_t bit) { return (r->data[(size_t)row * r->words + bit / 64] >> (bit % 64)) & 1; }
static inline void bits_set(BitRows *r, uint32_t row, uint32_t bit) { r->data[(size_t)row * r->words + bit / 64] |= UINT64_C(1) << (bit % 64); }
static BitRows new_rows(MsArena *a, size_t n, uint32_t words) { return (BitRows){.data = MS_ARENA_NEW_ARRAY(a, uint64_t, n * words + 1), .words = words}; }
static bool row_any(const BitRows *r, uint32_t row) {
  for (uint32_t w = 0; w < r->words; w++) if (r->data[(size_t)row * r->words + w] != 0) return true;
  return false;
}

typedef struct NextCand { uint32_t callee; bool implicit; } NextCand;

static int64_t compare_by_label(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  const Effects *e = (const Effects *)(void *)env;
  NextCand l = {0}, r = {0};
  __builtin_memcpy(&l, a, sizeof l);
  __builtin_memcpy(&r, b, sizeof r);
  if (l.implicit != r.implicit) return l.implicit ? 1 : -1;
  return ms_span_compare(e->nodes.ptr[l.callee].label, e->nodes.ptr[r.callee].label);
}

static uint32_t reach_path(Effects *e, uint32_t start, uint32_t bit, const uint32_t **path) {
  const uint32_t n = (uint32_t)e->nodes.len;
  uint32_t *parent = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, n), *queue = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, n),
           head = 0, tail = 0;
  NextCand *next = MS_ARENA_NEW_ARRAY(e->arena, NextCand, n);
  for (uint32_t i = 0; i < n; i++) parent[i] = REACH_NONE;
  queue[tail++] = start;
  while (head < tail) {
    const uint32_t at = queue[head++];
    const ReachNode *node = &e->nodes.ptr[at];
    uint32_t count = 0;
    for (uint32_t edge = 0; edge < node->edge_count; edge++) {
      const uint32_t callee = node->edges[edge].callee;
      if (bits_has(&e->out, callee, bit) && callee != start && parent[callee] == REACH_NONE) {
        next[count++] = (NextCand){.callee = callee, .implicit = node->edges[edge].implicit};
      }
    }
    ms_sort((uint8_t *)next, count, sizeof(NextCand), compare_by_label, (uint8_t *)(void *)e);
    for (uint32_t i = 0; i < count; i++) {
      const uint32_t callee = next[i].callee;
      if (parent[callee] != REACH_NONE) continue;
      parent[callee] = at;
      if (bits_has(&e->declared, callee, bit)) {
        uint32_t len = 1;
        for (uint32_t cur = callee; cur != start; cur = parent[cur]) len++;
        uint32_t *nodes = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, len);
        for (uint32_t pos = len, cur = callee; pos > 0; pos--, cur = parent[cur]) nodes[pos - 1] = cur;
        *path = nodes;
        return len;
      }
      queue[tail++] = callee;
    }
  }
  uint32_t *alone = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, 1);
  alone[0] = start;
  *path = alone;
  return 1;
}

static bool pass_up(Effects *e, uint32_t callee, uint32_t caller) {
  const bool keeps_own = row_any(&e->declared, caller), shields = e->nodes.ptr[caller].shields_ffi && e->ffi_bit != REACH_NONE;
  const uint32_t ffi_word = shields ? e->ffi_bit / 64 : 0, words = e->out.words;
  const uint64_t ffi_mask = shields ? (UINT64_C(1) << (e->ffi_bit % 64)) : 0;
  bool grew = false;
  for (uint32_t w = 0; w < words; w++) {
    const uint64_t fresh = e->out.data[(size_t)callee * words + w] & ~e->inner.data[(size_t)caller * words + w];
    if (fresh == 0) continue;
    e->inner.data[(size_t)caller * words + w] |= fresh;
    if (!keeps_own) {
      const uint64_t shown = (shields && w == ffi_word) ? (fresh & ~ffi_mask) : fresh;
      const uint64_t added = shown & ~e->out.data[(size_t)caller * words + w];
      if (added != 0) { e->out.data[(size_t)caller * words + w] |= added; grew = true; }
    }
  }
  return grew;
}

static bool permitted(const EffectScope *s, MsSpan effect) {
  if (!s->present) return true;
  for (uint32_t i = 0; i < s->count; i++) if (ms_effect_matches(s->patterns[i], effect)) return true;
  return false;
}

static bool unpermitted(const ReachNode *node, MsSpan effect, bool *by_cap) {
  *by_cap = false;
  if (node->cap.present && !permitted(&node->cap, effect)) { *by_cap = true; return true; }
  if (node->cap.present) return !(permitted(&node->allow_fn, effect) && permitted(&node->allow_file, effect));
  return (!node->allow_fn.present && !node->allow_file.present) || !(permitted(&node->allow_fn, effect) && permitted(&node->allow_file, effect));
}

static bool directly_reaches(const Effects *e, uint32_t node, uint32_t bit) {
  const ReachNode *c = &e->nodes.ptr[node];
  for (uint32_t edge = 0; edge < c->edge_count; edge++) {
    const uint32_t t = c->edges[edge].callee;
    if (bits_has(&e->declared, t, bit) || (!e->nodes.ptr[t].project && bits_has(&e->out, t, bit))) return true;
  }
  return false;
}

static uint32_t slot_of_name(const Effects *e, MsSpan name) {
  uint32_t lo = 0, hi = e->name_count;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const int64_t ord = ms_span_compare(e->names[mid], name);
    if (ord == 0) return mid;
    if (ord < 0) lo = mid + 1; else hi = mid;
  }
  return REACH_NONE;
}

static bool scope_covers_pattern(const EffectScope *s, MsSpan pattern) {
  for (uint32_t i = 0; i < s->count; i++) if (ms_effect_pattern_covers(s->patterns[i], pattern)) return true;
  return false;
}

static bool spans_contain(const MsSpan *items, uint32_t count, MsSpan item) {
  for (uint32_t i = 0; i < count; i++) if (ms_span_equal(items[i], item)) return true;
  return false;
}

static MsEffectNames intersect_permits(MsArena *arena, MsEffectNames base, const EffectScope *narrow) {
  if (!narrow->present) return base;
  MsSpan *out = MS_ARENA_NEW_ARRAY(arena, MsSpan, (size_t)base.count + narrow->count + 1);
  uint32_t count = 0;
  for (uint32_t i = 0; i < base.count; i++) {
    if (scope_covers_pattern(narrow, base.names[i]) && !spans_contain(out, count, base.names[i])) out[count++] = base.names[i];
  }
  const EffectScope base_scope = {.present = true, .patterns = base.names, .count = base.count};
  for (uint32_t i = 0; i < narrow->count; i++) {
    if (scope_covers_pattern(&base_scope, narrow->patterns[i]) && !spans_contain(out, count, narrow->patterns[i])) out[count++] = narrow->patterns[i];
  }
  return (MsEffectNames){.names = out, .count = count};
}

static MsEffectNames effective_permits(MsArena *arena, const EffectScope *cap, const EffectScope *fn, const EffectScope *file) {
  if (cap->present) {
    MsEffectNames res = {.names = cap->patterns, .count = cap->count};
    res = intersect_permits(arena, res, fn);
    return intersect_permits(arena, res, file);
  }
  if (!fn->present && !file->present) return (MsEffectNames){0};
  if (!fn->present) return (MsEffectNames){.names = file->patterns, .count = file->count};
  if (!file->present) return (MsEffectNames){.names = fn->patterns, .count = fn->count};
  return intersect_permits(arena, (MsEffectNames){.names = fn->patterns, .count = fn->count}, file);
}

static void resolve_effects(Effects *e, MsReach *reach) {
  const uint32_t n = (uint32_t)e->nodes.len;
  uint32_t *node_mods = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 1), *node_decls = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 1);
  reach->node_count = n; reach->node_modules = node_mods; reach->node_decls = node_decls;
  reach->declared = MS_ARENA_NEW_ARRAY(e->arena, MsEffectNames, (size_t)n + 1);
  reach->permits = MS_ARENA_NEW_ARRAY(e->arena, MsEffectNames, (size_t)n + 1);
  reach->purity = MS_ARENA_NEW_ARRAY(e->arena, MsPurity, (size_t)n + 1);
  size_t total = 0;
  for (uint32_t node = 0; node < n; node++) {
    const ReachNode *r = &e->nodes.ptr[node];
    node_mods[node] = r->module; node_decls[node] = r->decl_node; total += r->declared_count;
    if (r->project) reach->permits[node] = effective_permits(e->arena, &r->cap, &r->allow_fn, &r->allow_file);
  }
  MsSpan *all = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, total + 1);
  size_t filled = 0, distinct = 0;
  for (uint32_t node = 0; node < n; node++) for (uint32_t at = 0; at < e->nodes.ptr[node].declared_count; at++) all[filled++] = e->nodes.ptr[node].declared[at];
  ms_sort((uint8_t *)all, filled, sizeof(MsSpan), ms_sort_compare_spans, NULL);
  for (size_t i = 0; i < filled; i++) if (distinct == 0 || ms_span_compare(all[distinct - 1], all[i]) != 0) all[distinct++] = all[i];
  e->names = all; e->name_count = (uint32_t)distinct; e->ffi_bit = REACH_NONE;
  for (uint32_t bit = 0; bit < e->name_count; bit++) if (ms_span_is_text(e->names[bit], "ffi")) { e->ffi_bit = bit; break; }
  const uint32_t words = (e->name_count + 63) / 64;
  e->declared = new_rows(e->arena, n, words); e->inner = new_rows(e->arena, n, words); e->out = new_rows(e->arena, n, words);
  for (uint32_t node = 0; node < n; node++) {
    for (uint32_t at = 0; at < e->nodes.ptr[node].declared_count; at++) {
      const uint32_t bit = slot_of_name(e, e->nodes.ptr[node].declared[at]);
      bits_set(&e->declared, node, bit); bits_set(&e->out, node, bit);
    }
  }
  uint32_t *cstart = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 2), *fill = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 1);
  size_t etotal = 0;
  for (uint32_t node = 0; node < n; node++) {
    for (uint32_t edge = 0; edge < e->nodes.ptr[node].edge_count; edge++) { cstart[e->nodes.ptr[node].edges[edge].callee + 1]++; etotal++; }
  }
  for (uint32_t node = 0; node < n; node++) cstart[node + 1] += cstart[node];
  uint32_t *clist = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, etotal + 1);
  for (uint32_t node = 0; node < n; node++) {
    for (uint32_t edge = 0; edge < e->nodes.ptr[node].edge_count; edge++) {
      const uint32_t callee = e->nodes.ptr[node].edges[edge].callee;
      clist[cstart[callee] + fill[callee]++] = node;
    }
  }
  bool *indirect = MS_ARENA_NEW_ARRAY(e->arena, bool, (size_t)n + 1), *queued = MS_ARENA_NEW_ARRAY(e->arena, bool, (size_t)n + 1);
  uint32_t *work = MS_ARENA_NEW_ARRAY(e->arena, uint32_t, (size_t)n + 1), top = 0;
  for (uint32_t node = 0; node < n; node++) if (e->nodes.ptr[node].indirect_call) { indirect[node] = true; work[top++] = node; queued[node] = true; }
  while (top > 0) {
    const uint32_t callee = work[--top]; queued[callee] = false;
    for (uint32_t at = cstart[callee]; at < cstart[callee + 1]; at++) {
      const uint32_t caller = clist[at];
      if (!indirect[caller]) { indirect[caller] = true; if (!queued[caller]) { queued[caller] = true; work[top++] = caller; } }
    }
  }
  if (e->name_count > 0) {
    for (uint32_t node = 0; node < n; node++) if (row_any(&e->declared, node)) { work[top++] = node; queued[node] = true; }
    while (top > 0) {
      const uint32_t callee = work[--top]; queued[callee] = false;
      for (uint32_t at = cstart[callee]; at < cstart[callee + 1]; at++) {
        const uint32_t caller = clist[at];
        if (pass_up(e, callee, caller) && !queued[caller]) { queued[caller] = true; work[top++] = caller; }
      }
    }
    MsReachViolation *found = NULL;
    uint32_t vcount = 0, vcap = 0;
    for (uint32_t node = 0; node < n; node++) {
      uint32_t ntotal = 0, nfill = 0;
      for (uint32_t bit = 0; bit < e->name_count; bit++) ntotal += bits_has(&e->out, node, bit) ? 1u : 0u;
      MsSpan *nnames = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, (size_t)ntotal + 1);
      for (uint32_t bit = 0; bit < e->name_count; bit++) if (bits_has(&e->out, node, bit)) nnames[nfill++] = e->names[bit];
      reach->declared[node] = (MsEffectNames){.names = nnames, .count = ntotal};
      const ReachNode *c = &e->nodes.ptr[node];
      const bool external_fn = c->func == NULL && c->default_expr == NULL && c->decl != NULL && c->decl->kind == MS_D_FN && c->decl->u.fn.external;
      if (!c->project || (c->func == NULL && c->default_expr == NULL && c->decl->kind != MS_D_CONST && !(c->cap.present && external_fn))) continue;
      for (uint32_t bit = 0; bit < e->name_count; bit++) {
        const bool has_inner = bits_has(&e->inner, node, bit);
        const bool has_declared = bits_has(&e->declared, node, bit);
        if (!has_inner && !(c->cap.present && c->default_expr == NULL && has_declared)) continue;
        bool by_cap = false;
        if (!unpermitted(c, e->names[bit], &by_cap)) continue;
        if (!by_cap) {
          if (c->default_expr != NULL || !has_inner || has_declared) continue;
          if (c->entry && (!ms_span_is_text(e->names[bit], "ffi") || !directly_reaches(e, node, bit))) continue;
        }
        if (vcount == vcap) {
          const uint32_t next_cap = vcap == 0 ? 8 : vcap * 2;
          MsReachViolation *grown = MS_ARENA_NEW_ARRAY(e->arena, MsReachViolation, next_cap);
          for (uint32_t i = 0; i < vcount; i++) grown[i] = found[i];
          found = grown; vcap = next_cap;
        }
        const uint32_t *path = NULL, len = reach_path(e, node, bit, &path);
        MsSpan *labels = MS_ARENA_NEW_ARRAY(e->arena, MsSpan, len);
        for (uint32_t i = 0; i < len; i++) labels[i] = e->nodes.ptr[path[i]].label;
        const uint32_t first = len > 1 ? path[1] : node;
        MsPos pos = c->pos;
        for (uint32_t edge = 0; edge < c->edge_count; edge++) if (c->edges[edge].callee == first) { pos = c->edges[edge].pos; break; }
        const bool by_file = !by_cap && c->allow_file.present && !permitted(&c->allow_file, e->names[bit]);
        found[vcount++] = (MsReachViolation){.file = c->file, .pos = pos, .decl_pos = c->pos, .effect = e->names[bit],
                                             .path = labels, .path_count = len, .package_cap = by_cap,
                                             .file_header = by_file};
      }
    }
    reach->violations = found; reach->violation_count = vcount;
  }
  for (uint32_t node = 0; node < n; node++) {
    reach->purity[node] = reach->declared[node].count > 0 ? MS_PURITY_EFFECTFUL : indirect[node] ? MS_PURITY_AMBIENT_PURE : MS_PURITY_PURE;
  }
}

static void link_type_cleanup(Effects *e, uint32_t module, const MsDecl *decl) {
  const MsModuleInfo *info = &e->program->modules.ptr[module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsSymbol *sym = &e->program->symbols.ptr[id];
    if (sym->decl != decl || sym->def == 0) continue;
    const MsDef *def = ms_defs_get(&e->program->defs, sym->def);
    if (def == NULL) return;
    for (size_t i = 0; i < def->fields.len; i++) note_implicit_cleanup(e, def->fields.ptr[i].ty, decl->pos);
    for (size_t c = 0; c < def->cases.len; c++) {
      for (size_t f = 0; f < def->cases.ptr[c].fields.len; f++) note_implicit_cleanup(e, def->cases.ptr[c].fields.ptr[f].ty, decl->pos);
    }
    return;
  }
}

MsReach ms_check_effects(const MsCheckProgram *program, MsArena *arena) {
  Effects e = {.program = program, .arena = arena};
  e.equals = implicit_name(&e, "equals"); e.compare = implicit_name(&e, "compare"); e.to_string = implicit_name(&e, "to_string");
  e.to_json = implicit_name(&e, "to_json"); e.clone = implicit_name(&e, "clone"); e.next = implicit_name(&e, "next");
  e.hash = implicit_name(&e, "hash"); e.json_stringify = implicit_name(&e, "msstd_json_stringify");
  e.test_repr = implicit_name(&e, "msstd_test_repr");
  e.add = implicit_name(&e, "add"); e.subtract = implicit_name(&e, "subtract"); e.multiply = implicit_name(&e, "multiply");
  e.divide = implicit_name(&e, "divide"); e.remainder = implicit_name(&e, "remainder"); e.negate = implicit_name(&e, "negate");
  add_nodes(&e);
  const MsVisitor visitor = {.ctx = &e, .expr = visit_expr, .stmt = visit_stmt};
  for (uint32_t node = 0; node < e.nodes.len; node++) {
    e.holder = node; e.module = e.nodes.ptr[node].module;
    const MsFunc *func = e.nodes.ptr[node].func;
    const MsDecl *decl = e.nodes.ptr[node].decl;
    const MsExpr *default_expr = e.nodes.ptr[node].default_expr;
    if (default_expr != NULL) {
      ms_walk_expr(&visitor, default_expr);
    } else if (func != NULL) {
      const MsFacts *facts = &e.program->modules.ptr[e.module].facts;
      for (uint32_t p = 0; p < func->params.len; p++) {
        const MsParam *param = func->params.ptr[p];
        if (param->moving) note_implicit_cleanup(&e, ms_facts_type(facts, param->id), param->pos);
      }
      if (decl->kind == MS_D_IMPL) {
        const MsMethod *method = ms_method_of_func(func);
        if (method->consuming) {
          const MsMethodEntry *entry = ms_check_method_at(e.program, e.module, method->id);
          if (entry != NULL) note_implicit_cleanup(&e, entry->receiver, method->pos);
        }
      }
      ms_walk_block(&visitor, func->body);
    } else if (decl->kind == MS_D_CONST) {
      ms_walk_expr(&visitor, decl->u.konst.value);
    } else if (e.nodes.ptr[node].is_cleanup) {
      link_type_cleanup(&e, e.module, decl);
    }
  }
  if (e.generic_calls.len > 0) {
    bool changed = true;
    while (changed) {
      changed = false;
      for (size_t i = 0; i < e.generic_calls.len; i++) {
        const GenericCall *gc = &e.generic_calls.ptr[i];
        if (!gc->has_var) continue;
        const uint8_t add = e.nodes.ptr[gc->callee].generic_hooks & ~e.nodes.ptr[gc->caller].generic_hooks;
        if (add != 0) { e.nodes.ptr[gc->caller].generic_hooks |= add; changed = true; }
      }
    }
    e.use_override_pos = false;
    for (size_t i = 0; i < e.generic_calls.len; i++) {
      const GenericCall *gc = &e.generic_calls.ptr[i];
      const uint8_t hooks = e.nodes.ptr[gc->callee].generic_hooks;
      if (hooks == 0 || gc->type_arg_count == 0) continue;
      e.holder = gc->caller;
      for (uint32_t a = 0; a < gc->type_arg_count; a++) {
        if ((hooks & HOOK_TO_STRING) != 0) note_structural_method(&e, gc->type_args[a], e.to_string, gc->pos);
        if ((hooks & HOOK_TO_JSON) != 0) note_structural_method(&e, gc->type_args[a], e.to_json, gc->pos);
      }
    }
  }
  /* Bucket edges by caller node so edges appended after the main walk deduplicate cleanly in O(N + E). */
  const uint32_t nnodes = (uint32_t)e.nodes.len;
  uint32_t *estart = MS_ARENA_NEW_ARRAY(e.arena, uint32_t, (size_t)nnodes + 2);
  uint32_t *efill = MS_ARENA_NEW_ARRAY(e.arena, uint32_t, (size_t)nnodes + 1);
  for (size_t i = 0; i < e.edges.len; i++) estart[e.edges.ptr[i].node + 1]++;
  for (uint32_t node = 0; node < nnodes; node++) estart[node + 1] += estart[node];
  ScanEdge *grouped = MS_ARENA_NEW_ARRAY(e.arena, ScanEdge, e.edges.len + 1);
  for (size_t i = 0; i < e.edges.len; i++) {
    const uint32_t node = e.edges.ptr[i].node;
    grouped[estart[node] + efill[node]++] = e.edges.ptr[i];
  }
  /* `last_holder[callee]` is the holder + 1 that last took an edge to it; `last_slot[callee]` is its slot in `edges`. */
  uint32_t *last_holder = MS_ARENA_NEW_ARRAY(e.arena, uint32_t, (size_t)nnodes + 1);
  uint32_t *last_slot = MS_ARENA_NEW_ARRAY(e.arena, uint32_t, (size_t)nnodes + 1);
  for (uint32_t node = 0; node < nnodes; node++) {
    const uint32_t begin = estart[node], end = estart[node + 1];
    if (begin == end) continue;
    ReachEdge *edges = MS_ARENA_NEW_ARRAY(e.arena, ReachEdge, end - begin);
    uint32_t count = 0;
    for (uint32_t at = begin; at < end; at++) {
      const uint32_t callee = grouped[at].callee;
      if (last_holder[callee] == node + 1) {
        ReachEdge *prev = &edges[last_slot[callee]];
        if (prev->implicit && !grouped[at].implicit) {
          prev->pos = grouped[at].pos;
          prev->implicit = false;
        }
        continue;
      }
      last_holder[callee] = node + 1;
      last_slot[callee] = count;
      edges[count++] = (ReachEdge){.callee = callee, .pos = grouped[at].pos, .implicit = grouped[at].implicit};
    }
    e.nodes.ptr[node].edges = edges; e.nodes.ptr[node].edge_count = count;
  }
  MsReach reach = {0};
  resolve_effects(&e, &reach);
  if (e.issues.len > 0) {
    MsEffectDirectiveIssue *copy = MS_ARENA_NEW_ARRAY(arena, MsEffectDirectiveIssue, e.issues.len);
    for (size_t i = 0; i < e.issues.len; i++) copy[i] = e.issues.ptr[i];
    reach.directive_issues = copy; reach.directive_issue_count = (uint32_t)e.issues.len;
  }
  for (uint32_t m = 0; m < program->modules.len; m++) if (e.headers_loaded[m]) ms_directives_free(&e.headers[m]);
  node_list_free(&e.nodes); node_index_free(&e.by_decl); node_index_free(&e.cleanup_by_decl); default_map_free(&e.defaults);
  edge_list_free(&e.edges); generic_call_list_free(&e.generic_calls); issue_list_free(&e.issues);
  return reach;
}

uint32_t ms_reach_find(const MsReach *reach, uint32_t module, uint32_t decl_node) {
  for (uint32_t i = 0; i < reach->node_count; i++) if (reach->node_modules[i] == module && reach->node_decls[i] == decl_node) return i;
  return REACH_NONE;
}

void ms_effect_message(MsStrBuild *out, MsSpan label, const MsReachViolation *v) {
  ms_strbuild_append_text(out, "`"); ms_strbuild_append(out, label); ms_strbuild_append_text(out, "` reaches "); ms_strbuild_append(out, v->effect);
  if (v->path_count > 1) {
    ms_strbuild_append_text(out, ": ");
    for (uint32_t i = 0; i < v->path_count; i++) { ms_strbuild_append_text(out, i == 0 ? "" : " -> "); ms_strbuild_append(out, v->path[i]); }
  }
  if (v->package_cap) {
    ms_strbuild_append_text(out, "; this package's ms.toml does not declare "); ms_strbuild_append(out, v->effect);
    ms_strbuild_append_text(out, ", so add it to effects under [project] in the package manifest or remove the call");
    return;
  }
  ms_strbuild_append_text(out, v->file_header ? "; permit it in the file header with `// ms: allow_effect "
                                              : "; permit it with `// ms: allow_effect ");
  ms_strbuild_append(out, v->effect);
  ms_strbuild_append_text(out, "`, move the call to the caller, or take a capability parameter");
}
