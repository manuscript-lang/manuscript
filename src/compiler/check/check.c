/* compiler/check/check.c: checker entry point, diagnostic ordering/fixes, facts, std cache, and lazy std bodies. */
#include "compiler/check/check_internal.h"

#include <string.h>
#include "base/alloc.h"
#include "base/chars.h"
#include "base/fatal.h"
#include "base/sort.h"
#include "compiler/check/body.h"
#include "compiler/check/hooks.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"
#include "compiler/check/scope_walk.h"
#include "compiler/check/std_cache.h"
#include "compiler/project/project.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"

/* ---- module facts (facts.h) ---- */

void ms_facts_init(MsFacts *facts, MsArena *arena, uint32_t module, uint32_t node_count) {
  *facts = (MsFacts){.module = module, .node_count = node_count};
  if (node_count == 0) {
    return;
  }
  facts->types = MS_ARENA_NEW_ARRAY(arena, MsTy, node_count);
  facts->refs = MS_ARENA_NEW_ARRAY(arena, MsRef, node_count);
  facts->uses = MS_ARENA_NEW_ARRAY(arena, uint8_t, node_count);
  facts->last = MS_ARENA_NEW_ARRAY(arena, uint8_t, node_count);
  facts->local_counts = MS_ARENA_NEW_ARRAY(arena, uint32_t, node_count);
  facts->taken = MS_ARENA_NEW_ARRAY(arena, uint64_t, node_count);
  facts->escape_kept = MS_ARENA_NEW_ARRAY(arena, uint64_t, node_count);
  facts->escape_held = MS_ARENA_NEW_ARRAY(arena, uint64_t, node_count);
  facts->result_borrows = MS_ARENA_NEW_ARRAY(arena, uint64_t, node_count);
}

void ms_facts_add_call(MsFacts *facts, const MsCall *call) {
  ms_call_list_push(&facts->calls, *call);
}

void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion) {
  ms_conversion_list_push(&facts->conversions, *conversion);
}

static int64_t by_node(uint32_t left, uint32_t right) {
  return left < right ? -1 : left > right;
}

static int64_t compare_calls(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return by_node(((const MsCall *)(const void *)a)->node, ((const MsCall *)(const void *)b)->node);
}

static int64_t compare_conversions(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  return by_node(((const MsConversion *)(const void *)a)->node, ((const MsConversion *)(const void *)b)->node);
}

void ms_facts_finish(MsFacts *facts) {
  ms_sort((uint8_t *)(void *)facts->calls.ptr, facts->calls.len, sizeof(MsCall), compare_calls, NULL);
  size_t kept = 0; /* a call recorded again (its expression read a second time) keeps its last record */
  for (size_t at = 0; at < facts->calls.len; at++) {
    if (at + 1 < facts->calls.len && facts->calls.ptr[at + 1].node == facts->calls.ptr[at].node) {
      continue;
    }
    facts->calls.ptr[kept++] = facts->calls.ptr[at];
  }
  facts->calls.len = kept;
  ms_sort((uint8_t *)(void *)facts->conversions.ptr, facts->conversions.len, sizeof(MsConversion),
          compare_conversions, NULL);
}

/* The last entry for `node` in a table sorted by node (a later record replaces an earlier one). */
#define FIND_BY_NODE(list, node)                                                                             \
  do {                                                                                                       \
    size_t lo = 0;                                                                                           \
    size_t hi = (list)->len;                                                                                 \
    while (lo < hi) {                                                                                        \
      const size_t mid = lo + (hi - lo) / 2;                                                                 \
      if ((list)->ptr[mid].node <= (node)) {                                                                 \
        lo = mid + 1;                                                                                        \
      } else {                                                                                               \
        hi = mid;                                                                                            \
      }                                                                                                      \
    }                                                                                                        \
    return lo > 0 && (list)->ptr[lo - 1].node == (node) ? &(list)->ptr[lo - 1] : NULL;                     \
  } while (0)

const MsCall *ms_facts_call(const MsFacts *facts, MsNode node) {
  FIND_BY_NODE(&facts->calls, node);
}

const MsConversion *ms_facts_conversion(const MsFacts *facts, MsNode node) {
  FIND_BY_NODE(&facts->conversions, node);
}

MsTy ms_facts_read_type(const MsFacts *facts, MsNode node) {
  const MsConversion *conversion = ms_facts_conversion(facts, node);
  return conversion != NULL && conversion->kind == MS_CONV_NARROW ? conversion->to : ms_facts_type(facts, node);
}

const MsCloser *ms_facts_closer(const MsFacts *facts, MsNode node) {
  FIND_BY_NODE(&facts->closers, node);
}

/* ---- parsed standard-module cache (std_cache.h) ---- */

struct MsStdCache {
  MsNames names;
  MsArena arena;
  const MsModule **by_file; /* by name id of `@std/<name>`; NULL for every other name */
  size_t by_file_len;
};

MsStdCache *ms_std_cache_new(void) {
  MsStdCache *cache = ms_alloc_zeroed(sizeof *cache);
  ms_names_init(&cache->names);
  cache->arena = ms_arena_new();
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  MsModule **trees = MS_ARENA_NEW_ARRAY(&cache->arena, MsModule *, count == 0 ? 1 : count);
  MsName *files = MS_ARENA_NEW_ARRAY(&cache->arena, MsName, count == 0 ? 1 : count);
  for (size_t index = 0; index < count; index++) {
    MsStrBuild path = ms_strbuild_new();
    ms_strbuild_append_text(&path, "@std/");
    ms_strbuild_append(&path, sources[index].name);
    files[index] = ms_names_intern(&cache->names, ms_strbuild_span(&path));
    ms_strbuild_free(&path);
    MsModule *tree = MS_ARENA_NEW(&cache->arena, MsModule);
    MsDiag diag = {0};
    trees[index] = ms_parse(&cache->arena, &cache->names, sources[index].text, tree, &diag) ? tree : NULL;
  }
  cache->by_file_len = ms_names_count(&cache->names); /* the table is frozen from here on */
  cache->by_file = ms_alloc_zeroed(cache->by_file_len * sizeof *cache->by_file);
  for (size_t index = 0; index < count; index++) {
    cache->by_file[files[index]] = trees[index];
  }
  return cache;
}

void ms_std_cache_free(MsStdCache *cache) {
  if (cache == NULL) {
    return;
  }
  ms_free(cache->by_file);
  ms_arena_free(&cache->arena);
  ms_names_free(&cache->names);
  ms_free(cache);
}

const MsNames *ms_std_cache_names(const MsStdCache *cache) {
  return &cache->names;
}

const MsModule *ms_std_cache_tree(const MsStdCache *cache, MsName file) {
  return file < cache->by_file_len ? cache->by_file[file] : NULL;
}

/* ---- lazy bundled standard bodies ---- */

static uint64_t node_key(uint32_t module, uint32_t node) {
  return (uint64_t)module << 32 | node;
}

static int64_t compare_keys(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsMethodKey *a = (const MsMethodKey *)(const void *)left;
  const MsMethodKey *b = (const MsMethodKey *)(const void *)right;
  return a->key < b->key ? -1 : a->key > b->key;
}

static bool has_default(MsParams params) {
  for (uint32_t index = 0; index < params.len; index++) {
    if (params.ptr[index]->def != NULL) {
      return true;
    }
  }
  return false;
}

/* Lists a declaration with defaults and no body to set aside. */
static void list_defaults(MsCheckProgram *program, uint32_t module, uint32_t node, MsDecl *decl, MsMethod *method) {
  ms_deferred_body_list_push(&program->deferred_bodies,
                             (MsDeferredBody){.module = module, .node = node, .decl = decl, .method = method, .defaults_only = true});
  ms_method_key_list_push(&program->deferred_index,
                          (MsMethodKey){.key = node_key(module, node), .entry = (uint32_t)program->deferred_bodies.len - 1});
}

static void defer_function(MsCheckProgram *program, uint32_t module, MsDecl *decl, MsMethod *method) {
  MsFunc *func = method != NULL ? &method->func : &decl->u.fn;
  const uint32_t node = method != NULL ? method->id : decl->id;
  if ((func->body.len == 0 && func->lazy.end == 0) || func->external || func->bodiless) {
    if (has_default(func->params)) {
      list_defaults(program, module, node, decl, method);
    }
    return;
  }
  ms_deferred_body_list_push(&program->deferred_bodies,
                             (MsDeferredBody){.module = module, .node = node, .decl = decl, .method = method, .body = func->body});
  ms_method_key_list_push(&program->deferred_index,
                          (MsMethodKey){.key = node_key(module, node), .entry = (uint32_t)program->deferred_bodies.len - 1});
  func->body = (MsStmts){0};
  func->deferred = true;
}

const MsModule *ms_check_clone_for_deferral(MsCheckProgram *program, const MsModule *tree) {
  MsModule *copy = MS_ARENA_NEW(&program->arena, MsModule);
  *copy = *tree;
  copy->decls = MS_ARENA_NEW_ARRAY(&program->arena, MsDecl *, tree->ndecls ? tree->ndecls : 1);
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    MsDecl *decl = tree->decls[index];
    if (decl->kind != MS_D_FN && decl->kind != MS_D_IMPL) {
      copy->decls[index] = decl;
      continue;
    }
    MsDecl *own = MS_ARENA_NEW(&program->arena, MsDecl);
    *own = *decl;
    if (decl->kind == MS_D_IMPL && decl->u.impl.methods.len > 0) {
      own->u.impl.methods.ptr = MS_ARENA_NEW_ARRAY(&program->arena, MsMethod *, decl->u.impl.methods.len);
      for (uint32_t at = 0; at < decl->u.impl.methods.len; at++) {
        own->u.impl.methods.ptr[at] = MS_ARENA_NEW(&program->arena, MsMethod);
        *own->u.impl.methods.ptr[at] = *decl->u.impl.methods.ptr[at];
      }
    }
    copy->decls[index] = own;
  }
  return copy;
}

static void defer_std_bodies(MsCheckProgram *program) {
  for (uint32_t module = program->user_modules; module < program->modules.len; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      MsDecl *decl = (MsDecl *)(void *)tree->decls[index];
      if (decl->kind == MS_D_FN) {
        defer_function(program, module, decl, NULL);
      }
      if (decl->kind == MS_D_TYPE && has_default(decl->u.type.fields)) {
        list_defaults(program, module, decl->id, decl, NULL);
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        defer_function(program, module, decl, decl->u.impl.methods.ptr[at]);
      }
    }
  }
  ms_sort((uint8_t *)program->deferred_index.ptr, program->deferred_index.len, sizeof(MsMethodKey), compare_keys, NULL);
}

enum { HOOK_COUNT = MS_HOOK_COUNT }; /* at least the entries of MS_HOOK_METHODS */

/* A hook method (hooks.h) by the head of its receiver type: the head is what ms_check_method_targets compares
 * (see its same_head), so one lookup per type replaces a scan of the methods named by each hook. */
typedef struct HookTarget {
  uint64_t head;
  uint32_t module, node;
} HookTarget;

MS_LIST_DEFINE(HookTargetList, hook_target_list, HookTarget)

enum { HEAD_ANY = 0 }; /* a receiver that is a type variable fits every type */

typedef struct Reach {
  MsCheckProgram *program;
  MsDeferredBodyList *queue;  /* indices of the bodies restored and not yet scanned */
  uint32_t module;            /* the module whose facts the walk reads */
  uint8_t *typed;             /* per type id: its hook methods were restored */
  size_t typed_len;
  size_t bindings;            /* the bindings of the program already read */
  MsName hooks[HOOK_COUNT];   /* the hook names (hooks.h) some deferred method has; the rest need no lookup */
  size_t hook_count;
  HookTargetList targets;     /* the methods of those names by receiver head, sorted by head */
  bool any_done;              /* the methods with a type-variable receiver were restored */
} Reach;

/* The head of a type: its dense definition index, or else its kind and builtin. The low bit tells the two apart
 * without depending on heap addresses. */
static uint64_t head_of(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  const bool nominal = row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE || row->kind == MS_TY_NATIVE;
  if (nominal && row->def != 0) {
    return (uint64_t)row->def << 1;
  }
  return 1u | (uint64_t)row->kind << 8 | (uint64_t)row->builtin << 24;
}

static int64_t compare_targets(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const HookTarget *a = (const HookTarget *)(const void *)left;
  const HookTarget *b = (const HookTarget *)(const void *)right;
  if (a->head != b->head) {
    return a->head < b->head ? -1 : 1;
  }
  if (a->module != b->module) {
    return a->module < b->module ? -1 : 1;
  }
  return a->node < b->node ? -1 : a->node > b->node;
}

/* Lists the methods that carry a hook name, by receiver head. */
static void index_hook_targets(Reach *reach) {
  const MsCheckProgram *program = reach->program;
  const MsMethodKeyList *named = &program->method_index.by_name;
  for (size_t hook = 0; hook < reach->hook_count; hook++) {
    const uint64_t key = reach->hooks[hook];
    for (size_t at = ms_method_key_lower_bound(named, key); at < named->len && named->ptr[at].key == key; at++) {
      const MsMethodEntry *entry = &program->methods.ptr[named->ptr[at].entry];
      if (entry->source == NULL) {
        continue;
      }
      const bool any = ms_ty_kind(&program->types, entry->receiver) == MS_TY_VARIABLE;
      hook_target_list_push(&reach->targets, (HookTarget){.head = any ? HEAD_ANY : head_of(program, entry->receiver),
                                                          .module = entry->module, .node = entry->source->id});
    }
  }
  ms_sort((uint8_t *)reach->targets.ptr, reach->targets.len, sizeof(HookTarget), compare_targets, NULL);
}

/* Restores the deferred body of the function or method the reference names, and queues it. */
static void reach_node(Reach *reach, uint32_t module, uint32_t node) {
  if (module < reach->program->user_modules || module >= reach->program->modules.len) {
    return;
  }
  const MsMethodKeyList *index = &reach->program->deferred_index;
  const uint64_t key = node_key(module, node);
  const size_t low = ms_method_key_lower_bound(index, key);
  if (low >= index->len || index->ptr[low].key != key) {
    return;
  }
  MsDeferredBody *entry = &reach->program->deferred_bodies.ptr[index->ptr[low].entry];
  if (entry->restored) {
    return;
  }
  entry->restored = true;
  if (!entry->defaults_only) {
    MsFunc *func = entry->method != NULL ? &entry->method->func : &entry->decl->u.fn;
    func->body = entry->body;
    if (func->lazy.end != 0) {
      MsDiag diag = {0};
      const MsBodyRange range = func->lazy;
      func->lazy = (MsBodyRange){0};
      if (!ms_parse_body(&reach->program->arena, reach->program->names, reach->program->modules.ptr[module].source, range,
                         &func->body, &diag)) {
        ms_fatal(MS_FATAL_INVARIANT, "a bundled standard body does not parse (stale body index)");
      }
      entry->body = func->body;
    }
    func->deferred = false;
  }
  ms_deferred_body_list_push(reach->queue, *entry);
}

/* Restores the hook methods (hooks.h) of `ty` and of the types it is made of: its arguments, fields and cases. A
 * method is found by the head of a type (its definition or builtin), so fields are read as declared, not with the
 * arguments substituted: the walk is finite even for a recursive generic type. */
static void reach_target(void *ctx, uint32_t module, uint32_t node);
static void reach_type(Reach *reach, MsTy ty) {
  MsCheckProgram *program = reach->program;
  if (ty == MS_TY_NONE || ty >= program->types.rows.len) {
    return;
  }
  if (ty >= reach->typed_len) {
    const size_t grown = program->types.rows.len + 64;
    reach->typed = ms_realloc(reach->typed, grown);
    memset(reach->typed + reach->typed_len, 0, grown - reach->typed_len);
    reach->typed_len = grown;
  }
  if (reach->typed[ty] != 0) {
    return;
  }
  reach->typed[ty] = 1;
  if (ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE) {
    const HookTargetList *targets = &reach->targets;
    const uint64_t head = head_of(program, ty);
    size_t low = 0, high = targets->len;
    while (low < high) {
      const size_t mid = low + (high - low) / 2;
      if (targets->ptr[mid].head < head) {
        low = mid + 1;
      } else {
        high = mid;
      }
    }
    for (; low < targets->len && targets->ptr[low].head == head; low++) {
      reach_node(reach, targets->ptr[low].module, targets->ptr[low].node);
    }
    /* The methods with a type-variable receiver (head 0, sorted first) fit every type: restored once. */
    for (size_t at = 0; !reach->any_done && at < targets->len && targets->ptr[at].head == HEAD_ANY; at++) {
      reach_node(reach, targets->ptr[at].module, targets->ptr[at].node);
    }
    reach->any_done = true;
  }
  for (size_t index = 0; index < ms_ty_arg_count(&program->types, ty); index++) {
    reach_type(reach, ms_ty_args(&program->types, ty)[index]);
  }
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t index = 0; def != NULL && index < def->fields.len; index++) {
    reach_type(reach, def->fields.ptr[index].ty);
  }
  for (size_t index = 0; def != NULL && index < def->cases.len; index++) {
    for (size_t at = 0; at < def->cases.ptr[index].fields.len; at++) {
      reach_type(reach, def->cases.ptr[index].fields.ptr[at].ty);
    }
  }
}

static void reach_ref(Reach *reach, const MsRef *ref) {
  if (ref != NULL && ref->kind != MS_REF_NONE) {
    reach_node(reach, ref->decl.module, ref->decl.node);
  }
}

static void reach_target(void *ctx, uint32_t module, uint32_t node) {
  reach_node(ctx, module, node);
}

static void reach_expr(void *ctx, const MsExpr *expr) {
  Reach *reach = ctx;
  const MsFacts *facts = &reach->program->modules.ptr[reach->module].facts;
  if (expr->id >= facts->node_count) {
    return;
  }
  reach_ref(reach, ms_facts_ref(facts, expr->id));
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(facts, expr->id);
    if (call != NULL) {
      reach_ref(reach, &call->callee);
      for (uint32_t at = 0; at < call->type_arg_count; at++) {
        reach_type(reach, call->type_args[at]);
      }
      ms_check_instantiation_targets(reach->program, call, reach_target, reach);
    }
  }
  reach_type(reach, ms_facts_type(facts, expr->id));
  const MsConversion *conversion = ms_facts_conversion(facts, expr->id);
  if (conversion != NULL && conversion->kind == MS_CONV_INTERFACE_VIEW) {
    ms_check_view_targets(reach->program, conversion, reach_target, reach);
  }
}

static void scan_decl(Reach *reach, uint32_t module, const MsDecl *decl) {
  reach->module = module;
  ms_walk_decl(&(MsVisitor){.ctx = reach, .expr = reach_expr}, decl);
}

static void restore_reached(MsCheckProgram *program) {
  MsDeferredBodyList queue = {0};
  Reach reach = {.program = program, .queue = &queue};
  for (int hook = 0; hook < MS_HOOK_COUNT; hook++) {
    MsName name = MS_NAME_EMPTY;
    if (!ms_names_find(program->names, ms_span_of_text(ms_hook_name((MsHook)hook)), &name)) {
      continue;
    }
    for (size_t at = 0; at < program->deferred_bodies.len; at++) {
      const MsDeferredBody *entry = &program->deferred_bodies.ptr[at];
      if (entry->method != NULL && entry->method->func.name == name) {
        reach.hooks[reach.hook_count++] = name;
        break;
      }
    }
  }
  index_hook_targets(&reach);
  for (uint32_t module = 0; module < program->user_modules; module++) {
    const MsModule *tree = program->modules.ptr[module].tree;
    for (uint32_t index = 0; index < tree->ndecls; index++) {
      scan_decl(&reach, module, tree->decls[index]);
    }
  }
  const char *const roots[] = {
#define MS_HOOK_ITEM(text) text,
      MS_ROOT_FUNCTIONS(MS_HOOK_ITEM)
#undef MS_HOOK_ITEM
  };
  for (size_t index = 0; index < program->deferred_bodies.len; index++) {
    const MsDeferredBody *entry = &program->deferred_bodies.ptr[index];
    if (entry->method != NULL) {
      continue;
    }
    for (size_t at = 0; at < sizeof roots / sizeof roots[0]; at++) {
      if (ms_span_is_text(ms_names_span(program->names, entry->decl->u.fn.name), roots[at])) {
        reach_node(&reach, entry->module, entry->node);
      }
    }
  }
  do {
    while (queue.len > 0) {
      MsDeferredBody entry = queue.ptr[queue.len - 1];
      queue.len--;
      reach.module = entry.module;
      if (entry.decl->kind == MS_D_TYPE) {
        ms_walk_decl(&(MsVisitor){.ctx = &reach, .expr = reach_expr}, entry.decl);
        continue;
      }
      if (!entry.defaults_only) {
        ms_check_deferred_body(program, entry.module, entry.decl, entry.method);
      }
      const MsFunc *func = entry.method != NULL ? &entry.method->func : &entry.decl->u.fn;
      ms_walk_callable(&(MsVisitor){.ctx = &reach, .expr = reach_expr}, func->params, func->body);
    }
    /* A binding or parameter of a type is closed where its scope ends: no expression need name the type. */
    for (; reach.bindings < program->bindings.len; reach.bindings++) {
      reach_type(&reach, program->bindings.ptr[reach.bindings].ty);
    }
  } while (queue.len > 0);
  ms_free(reach.typed);
  hook_target_list_free(&reach.targets);
  ms_deferred_body_list_free(&queue);
}

void ms_check_lazy_std_free(MsCheckProgram *program) {
  ms_deferred_body_list_free(&program->deferred_bodies);
  ms_method_key_list_free(&program->deferred_index);
}

/* ---- diagnostic ordering & message fixes ---- */

/* The position of a declaration among its module's, counting from 1; 0 for what precedes the first (imports). */
static uint32_t declaration_of(const MsCheckProgram *program, const MsCheckDiag *diag) {
  const MsModule *tree = program->modules.ptr[diag->module].tree;
  uint32_t found = 0;
  for (uint32_t index = 0; index < tree->ndecls; index++) {
    if (tree->decls[index]->pos.offset <= diag->pos.offset) {
      found = index + 1;
    }
  }
  /* An unannotated constant takes its type from its value while the declarations are read: ahead of the bodies and of
   * the annotated constants, which are checked against their annotation after them. */
  const bool annotated_constant = found != 0 && tree->decls[found - 1]->kind == MS_D_CONST && tree->decls[found - 1]->u.konst.ty != NULL;
  return annotated_constant ? found + tree->ndecls : found;
}

static bool in_body(const MsCheckDiag *diag) {
  return diag->stage == MS_STAGE_SIDE || diag->stage == MS_STAGE_WALK;
}

/* Imports are bound before anything is declared; declarations come next, then bodies. */
static int64_t stage_rank(const MsCheckDiag *diag) {
  if (diag->stage == MS_STAGE_IMPORTS) {
    return -1;
  }
  return diag->stage == MS_STAGE_FINAL ? 2 : (in_body(diag) ? 1 : 0);
}

static int64_t compare_diags(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const MsCheckProgram *program = (const MsCheckProgram *)__builtin_assume_aligned(env, _Alignof(MsCheckProgram));
  const MsCheckDiag *a = (const MsCheckDiag *)__builtin_assume_aligned(left, _Alignof(MsCheckDiag));
  const MsCheckDiag *b = (const MsCheckDiag *)__builtin_assume_aligned(right, _Alignof(MsCheckDiag));
  if (a->module != b->module) {
    return (int64_t)a->module - (int64_t)b->module;
  }
  if (stage_rank(a) != stage_rank(b)) {
    return stage_rank(a) - stage_rank(b);
  }
  if (!in_body(a)) {
    return 0; /* the passes before bodies already run in the oracle's order */
  }
  const int64_t decl = (int64_t)declaration_of(program, a) - (int64_t)declaration_of(program, b);
  if (decl != 0) {
    return decl;
  }
  return a->ends_decl == b->ends_decl ? 0 : (a->ends_decl ? 1 : -1);
}

static uint32_t diag_slot(const MsCheckDiag *diag) {
  return diag->anchor != 0 ? diag->anchor : diag->pos.offset;
}

static int64_t by_position(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsCheckDiag *a = (const MsCheckDiag *)__builtin_assume_aligned(left, _Alignof(MsCheckDiag));
  const MsCheckDiag *b = (const MsCheckDiag *)__builtin_assume_aligned(right, _Alignof(MsCheckDiag));
  return (int64_t)diag_slot(a) - (int64_t)diag_slot(b);
}

/* Within one declaration's body diagnostics, the body walk's own order is kept and what the side passes found is
 * slipped in by position: before the first walk diagnostic that lies after it. */
static void merge_group(MsCheckDiag *group, size_t count) {
  MsCheckDiagList side = {0};
  MsCheckDiagList walk = {0};
  for (size_t index = 0; index < count; index++) {
    ms_check_diag_list_push(group[index].stage == MS_STAGE_SIDE ? &side : &walk, group[index]);
  }
  ms_sort((uint8_t *)side.ptr, side.len, sizeof(MsCheckDiag), by_position, NULL);
  size_t next = 0, at = 0;
  for (size_t index = 0; index < walk.len; index++) {
    while (next < side.len && diag_slot(&side.ptr[next]) < walk.ptr[index].pos.offset) {
      group[at++] = side.ptr[next++];
    }
    group[at++] = walk.ptr[index];
  }
  while (next < side.len) {
    group[at++] = side.ptr[next++];
  }
  ms_check_diag_list_free(&side);
  ms_check_diag_list_free(&walk);
}

static void order_diagnostics(MsCheckProgram *program) {
  MsCheckDiag *all = program->diagnostics.ptr;
  const size_t total = program->diagnostics.len;
  ms_sort((uint8_t *)all, total, sizeof(MsCheckDiag), compare_diags, (uint8_t *)program);
  size_t start = 0;
  while (start < total) {
    size_t end = start + 1;
    while (end < total && compare_diags((uint8_t *)program, (const uint8_t *)&all[start], (const uint8_t *)&all[end]) == 0) {
      end++;
    }
    if (in_body(&all[start]) && !all[start].ends_decl) {
      merge_group(all + start, end - start);
    }
    start = end;
  }
  /* A finding made twice at one place (a signature resolved by two passes) is one finding. */
  size_t kept = 0;
  for (size_t index = 0; index < total; index++) {
    bool again = false;
    for (size_t before = 0; before < kept && !again; before++) {
      const MsCheckDiag *a = &all[before];
      const MsCheckDiag *b = &all[index];
      again = a->module == b->module && a->pos.offset == b->pos.offset && a->phase == b->phase &&
              ms_span_equal(ms_string_span(&a->message), ms_string_span(&b->message));
    }
    if (again) {
      continue;
    }
    all[kept++] = all[index];
  }
  program->diagnostics.len = kept;
}

/* The one name a trailing `; did you mean 'name'?` suggests; empty when there is none or several. */
static MsSpan single_suggestion(MsSpan message) {
  static const char MARK[] = "; did you mean '";
  const size_t mark = sizeof(MARK) - 1;
  for (size_t at = 0; at + mark < message.len; at++) {
    if (__builtin_memcmp(message.ptr + at, MARK, mark) != 0) {
      continue;
    }
    const uint8_t *name = message.ptr + at + mark;
    const size_t room = message.len - at - mark;
    size_t length = 0;
    while (length < room && name[length] != '\'') {
      length++;
    }
    const bool last = length > 0 && length + 2 == room && name[length + 1] == '?';
    return last ? ms_span_of(name, length) : (MsSpan){0};
  }
  return (MsSpan){0};
}

static void attach_message_fixes(MsCheckProgram *program) {
  for (size_t index = 0; index < program->diagnostics.len; index++) {
    MsCheckDiag *diag = &program->diagnostics.ptr[index];
    const MsSpan source = program->modules.ptr[diag->module].source;
    const MsSpan name = single_suggestion(ms_string_span(&diag->message));
    /* an arm naming no case of the enum is reported without an edit */
    if (diag->has_fix || diag->stage == MS_STAGE_IMPORTS ||
        ms_span_starts_with_text(ms_string_span(&diag->message), "unknown case ") || name.len == 0 ||
        diag->pos.offset >= source.len) {
      continue;
    }
    size_t length = 0;
    while (diag->pos.offset + length < source.len &&
           (ms_ascii_is_alnum(source.ptr[diag->pos.offset + length]) ||
            source.ptr[diag->pos.offset + length] == '_')) {
      length++;
    }
    if (length == 0) {
      continue;
    }
    diag->has_fix = true;
    diag->fix_pos = diag->pos;
    diag->fix_end = (MsPos){.line = diag->pos.line, .column = diag->pos.column + (uint32_t)length,
                            .offset = diag->pos.offset + (uint32_t)length};
    diag->fix_text = ms_string_from_span(name);
  }
}

/* ---- driver entry point ---- */

static void check_graph(MsCheckProgram *program, MsNames *names, const MsGraph *graph, const MsCheckOptions *opts) {
  const bool lazy_std = opts->lazy_std;
  const bool all_std = opts->all_std;
  const MsStdCache *cache = opts->cache;
  ms_check_program_init(program, names);
  program->std_cache = cache;
  program->all_std = all_std;
  program->lazy_std = lazy_std;
  for (size_t index = 0; index < graph->count; index++) {
    const MsGraphModule *module = &graph->modules[index];
    const MsName file = ms_names_intern(names, module->name);
    const uint32_t added = ms_check_add_module(program, file, &module->syntax);
    program->modules.ptr[added].targets = module->targets;
    program->modules.ptr[added].source = module->source;
    program->modules.ptr[added].missing = module->missing;
    if (module->std_name.len != 0) {
      MsStrBuild id = ms_strbuild_new();
      ms_strbuild_append_text(&id, "@std/");
      ms_strbuild_append(&id, module->std_name);
      program->modules.ptr[added].id = ms_names_intern(names, ms_strbuild_span(&id));
      ms_strbuild_free(&id);
    }
    for (size_t p = 0; p < graph->package_count; p++) {
      const MsGraphPackage *pkg = &graph->packages[p];
      const bool prefix_match =
          pkg->prefix.len > 0 && ms_span_starts_with(module->name, pkg->prefix) &&
          (module->name.len == pkg->prefix.len || pkg->prefix.ptr[pkg->prefix.len - 1] == '/' ||
           module->name.ptr[pkg->prefix.len] == '/');
      if (!pkg->member && prefix_match) {
        program->modules.ptr[added].from_package = true;
        program->modules.ptr[added].package_effect_count = pkg->effect_count;
        if (pkg->effect_count > 0) {
          MsSpan *copy = MS_ARENA_NEW_ARRAY(&program->arena, MsSpan, pkg->effect_count);
          for (size_t e = 0; e < pkg->effect_count; e++) {
            copy[e] = ms_arena_copy(&program->arena, pkg->effects[e]);
          }
          program->modules.ptr[added].package_effects = copy;
        }
        break;
      }
    }
  }
  program->user_modules = (uint32_t)program->modules.len;
  ms_check_load_std(program);
  for (uint32_t index = 0; index < program->modules.len; index++) {
    ms_check_declare(program, index);
  }
  ms_check_index_prelude(program);
  for (uint32_t index = 0; index < program->modules.len; index++) {
    ms_check_bind_imports(program, index);
  }
  /* The standard modules may import each other, so each pass runs over all of them before the next. */
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_type_variables(program, index);
    }
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_aliases(program, index);
    }
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_signatures(program, index);
    }
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (!ms_check_is_user_module(program, index)) {
      ms_check_methods(program, index);
    }
  }
  for (uint32_t index = 0; index < program->user_modules; index++) {
    if (!ms_check_is_user_module(program, index)) {
      continue;
    }
    program->stage = MS_STAGE_IMPORTS;
    ms_check_report_imports(program, index, graph->modules[index].source);
    program->stage = MS_STAGE_DECLARATIONS;
    ms_check_type_variables(program, index);
    ms_check_aliases(program, index);
    ms_check_signatures(program, index);
    ms_check_methods(program, index);
    ms_check_constants(program, index);
    ms_check_exports(program, index);
    program->stage = MS_STAGE_SIDE;
    ms_check_mutation(program, index, graph->modules[index].source);
    ms_check_shadowing(program, index);
    const size_t before_names = program->diagnostics.len;
    ms_check_names(program, index);
    ms_check_defer(program, before_names);
    ms_check_returns(program, index);
    program->stage = MS_STAGE_DECLARATIONS;
  }
  program->stage = MS_STAGE_WALK;
  MsModCache mod_cache;
  ms_mod_cache_begin(&mod_cache, program, opts->mod_cache, opts->no_mod_cache);
  if (lazy_std) {
    defer_std_bodies(program);
  }
  for (uint32_t index = 0; index < program->modules.len; index++) {
    if (index < program->user_modules && ms_mod_cache_try_load(&mod_cache, program, index)) {
      continue;
    }
    const size_t bindings_from = program->bindings.len;
    const size_t type_refs_from = program->type_refs.len;
    const size_t pending_bounds_from = program->pending_bounds.len;
    const size_t diags_from = program->diagnostics.len;
    const size_t ownership_from = program->ownership.len;
    ms_check_bodies(program, index, index < program->user_modules ? graph->modules[index].source : (MsSpan){0});
    if (index < program->user_modules) {
      ms_mod_cache_save(&mod_cache, program, index, bindings_from, type_refs_from, pending_bounds_from, diags_from,
                        ownership_from);
    }
  }
  ms_mod_cache_end(&mod_cache, opts->defer_mod_prune, opts->mod_keep_keys, opts->mod_any_stored);
  if (lazy_std) {
    restore_reached(program);
  }
  ms_check_release_rest(program);
  ms_check_flush_pending_bounds(program);
  program->stage = MS_STAGE_FINAL; /* found once every body was walked: listed after them */
  ms_check_finite_types(program);
  ms_check_finite_functions(program);
  program->stage = MS_STAGE_WALK;
  for (uint32_t index = 0; index < program->user_modules; index++) {
    if (!ms_check_is_user_module(program, index)) {
      continue;
    }
    const MsModule *tree = program->modules.ptr[index].tree;
    for (uint32_t at = 0; at < tree->ndecls; at++) {
      ms_check_fallthrough(program, index, tree->decls[at]);
    }
  }
  order_diagnostics(program);
  attach_message_fixes(program);
}

void ms_check_graph_with(MsCheckProgram *program, MsNames *names, const MsGraph *graph,
                         const MsCheckOptions *options) {
  const MsCheckOptions none = {0};
  const MsCheckOptions *opts = options != NULL ? options : &none;
  check_graph(program, names, graph, opts);
}
