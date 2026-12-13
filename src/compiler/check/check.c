/* compiler/check/check.c: checker entry point, diagnostic ordering/fixes, facts, std cache, and lazy std bodies. */
#include "compiler/check/check_internal.h"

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
  if (node_count == 0) return;
  facts->types = MS_ARENA_NEW_ARRAY(arena, MsTy, node_count);
  facts->refs = MS_ARENA_NEW_ARRAY(arena, MsRef, node_count);
  facts->uses = MS_ARENA_NEW_ARRAY(arena, uint8_t, node_count);
  facts->last = MS_ARENA_NEW_ARRAY(arena, uint8_t, node_count);
  facts->local_counts = MS_ARENA_NEW_ARRAY(arena, uint32_t, node_count);
  facts->result_borrows = MS_ARENA_NEW_ARRAY(arena, uint64_t, node_count);
}

void ms_facts_add_call(MsFacts *facts, const MsCall *call) { ms_call_list_push(&facts->calls, *call); }
void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion) { ms_conversion_list_push(&facts->conversions, *conversion); }

static int64_t by_node(uint32_t l, uint32_t r) { return l < r ? -1 : l > r; }
static int64_t compare_calls(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; return by_node(((const MsCall *)(const void *)a)->node, ((const MsCall *)(const void *)b)->node);
}
static int64_t compare_conversions(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env; return by_node(((const MsConversion *)(const void *)a)->node, ((const MsConversion *)(const void *)b)->node);
}

/* Sorts the entries added since the last finish (stably) and merges them into the sorted earlier ones, so a module whose
 * bodies finish one at a time does not re-sort everything it already holds. Returns whether the added entries all
 * followed the earlier ones, which leaves every earlier entry where it was. */
static bool merge_added(uint8_t *items, size_t done, size_t count, size_t size, MsSortCompare compare) {
  uint8_t *added = items + done * size;
  ms_sort(added, count - done, size, compare, NULL);
  if (done == 0 || done == count || compare(NULL, added - size, added) <= 0) return true;
  const size_t tail = count - done;
  uint8_t *copy = ms_alloc(tail * size);
  __builtin_memcpy(copy, added, tail * size);
  size_t l = done, r = tail, out = count;
  while (r > 0) {
    const bool left = l > 0 && compare(NULL, items + (l - 1) * size, copy + (r - 1) * size) > 0;
    const uint8_t *from = left ? items + --l * size : copy + --r * size;
    __builtin_memmove(items + --out * size, from, size);
  }
  ms_free(copy);
  return false;
}

void ms_facts_index_conversions(MsFacts *facts) {
  const size_t words = ((size_t)facts->node_count + 64) / 64;
  if (facts->conversion_bits == NULL) facts->conversion_bits = ms_alloc_zeroed(words * sizeof *facts->conversion_bits);
  for (size_t i = facts->conversions_indexed; i < facts->conversions.len; i++) {
    const MsNode node = facts->conversions.ptr[i].node;
    if (node < facts->node_count) facts->conversion_bits[node / 64] |= UINT64_C(1) << (node % 64);
  }
  facts->conversions_indexed = facts->conversions.len;
}

void ms_facts_finish(MsFacts *facts) {
  const size_t done = facts->call_at != NULL && facts->calls_indexed <= facts->calls.len ? facts->calls_indexed : 0;
  const bool appended = merge_added((uint8_t *)(void *)facts->calls.ptr, done, facts->calls.len, sizeof(MsCall), compare_calls);
  const size_t first = appended && done != 0 ? done - 1 : 0; /* the last earlier call may share its node with the first added */
  size_t kept = first;
  for (size_t i = kept; i < facts->calls.len; i++) {
    if (i + 1 < facts->calls.len && facts->calls.ptr[i + 1].node == facts->calls.ptr[i].node) continue;
    facts->calls.ptr[kept++] = facts->calls.ptr[i];
  }
  facts->calls.len = kept;
  if (appended && done != 0) {
    for (size_t i = first; i < kept; i++) {
      if (facts->calls.ptr[i].node < facts->node_count) facts->call_at[facts->calls.ptr[i].node] = (uint32_t)i + 1;
    }
    facts->calls_indexed = kept;
  } else {
    ms_facts_index_calls(facts);
  }
  const size_t sorted = facts->conversions_indexed <= facts->conversions.len ? facts->conversions_indexed : 0;
  if (!merge_added((uint8_t *)(void *)facts->conversions.ptr, sorted, facts->conversions.len, sizeof(MsConversion), compare_conversions)) {
    facts->conversions_indexed = 0;
  }
  ms_facts_index_conversions(facts);
}

#define FIND_BY_NODE(list, node)                                                                             \
  do {                                                                                                       \
    size_t lo = 0, hi = (list)->len;                                                                         \
    while (lo < hi) {                                                                                        \
      const size_t mid = lo + (hi - lo) / 2;                                                                 \
      if ((list)->ptr[mid].node <= (node)) lo = mid + 1; else hi = mid;                                      \
    }                                                                                                        \
    return lo > 0 && (list)->ptr[lo - 1].node == (node) ? &(list)->ptr[lo - 1] : NULL;                     \
  } while (0)

void ms_facts_index_calls(MsFacts *facts) {
  facts->call_at = ms_realloc(facts->call_at, ((size_t)facts->node_count + 1) * sizeof *facts->call_at);
  __builtin_memset(facts->call_at, 0, ((size_t)facts->node_count + 1) * sizeof *facts->call_at);
  for (size_t i = 0; i < facts->calls.len; i++) {
    if (facts->calls.ptr[i].node < facts->node_count) facts->call_at[facts->calls.ptr[i].node] = (uint32_t)i + 1;
  }
  facts->calls_indexed = facts->calls.len;
}

const MsCall *ms_facts_call(const MsFacts *facts, MsNode node) {
  if (facts->call_at != NULL && facts->calls.len == facts->calls_indexed && node < facts->node_count) {
    return facts->call_at[node] != 0 ? &facts->calls.ptr[facts->call_at[node] - 1] : NULL;
  }
  FIND_BY_NODE(&facts->calls, node);
}
const MsConversion *ms_facts_conversion(const MsFacts *facts, MsNode node) {
  if (facts->conversion_bits != NULL && facts->conversions.len == facts->conversions_indexed && node < facts->node_count &&
      (facts->conversion_bits[node / 64] >> (node % 64) & 1) == 0) {
    return NULL;
  }
  FIND_BY_NODE(&facts->conversions, node);
}
const MsConversion *ms_facts_conversion_of(const MsFacts *facts, MsNode node, MsConversionKind kind) {
  const MsConversion *last = ms_facts_conversion(facts, node);
  for (; last != NULL && last >= facts->conversions.ptr && last->node == node; last--) if (last->kind == kind) return last;
  return NULL;
}
const MsCloser *ms_facts_closer(const MsFacts *facts, MsNode node) { FIND_BY_NODE(&facts->closers, node); }

/* ---- parsed standard-module cache (std_cache.h) ---- */

struct MsStdCache { MsNames names; MsArena arena; const MsModule **by_file; size_t by_file_len; };

MsStdCache *ms_std_cache_new(void) {
  MsStdCache *cache = ms_alloc_zeroed(sizeof *cache);
  ms_names_init(&cache->names);
  cache->arena = ms_arena_new();
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  MsModule **trees = MS_ARENA_NEW_ARRAY(&cache->arena, MsModule *, count == 0 ? 1 : count);
  MsName *files = MS_ARENA_NEW_ARRAY(&cache->arena, MsName, count == 0 ? 1 : count);
  for (size_t i = 0; i < count; i++) {
    MsStrBuild path = ms_strbuild_new();
    ms_std_path(&path, sources[i].name);
    files[i] = ms_names_intern(&cache->names, ms_strbuild_span(&path));
    ms_strbuild_free(&path);
    MsModule *tree = MS_ARENA_NEW(&cache->arena, MsModule);
    MsDiag diag = {0};
    trees[i] = ms_parse(&cache->arena, &cache->names, sources[i].text, tree, &diag) ? tree : NULL;
  }
  cache->by_file_len = ms_names_count(&cache->names);
  cache->by_file = ms_alloc_zeroed(cache->by_file_len * sizeof *cache->by_file);
  for (size_t i = 0; i < count; i++) cache->by_file[files[i]] = trees[i];
  return cache;
}

void ms_std_cache_free(MsStdCache *cache) {
  if (cache == NULL) return;
  ms_free(cache->by_file);
  ms_arena_free(&cache->arena);
  ms_names_free(&cache->names);
  ms_free(cache);
}

const MsNames *ms_std_cache_names(const MsStdCache *cache) { return &cache->names; }
const MsModule *ms_std_cache_tree(const MsStdCache *cache, MsName file) { return file < cache->by_file_len ? cache->by_file[file] : NULL; }

/* ---- lazy bundled standard bodies ---- */

static uint64_t node_key(uint32_t module, uint32_t node) { return (uint64_t)module << 32 | node; }

static int64_t compare_keys(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsMethodKey *a = (const MsMethodKey *)(const void *)left, *b = (const MsMethodKey *)(const void *)right;
  return a->key < b->key ? -1 : a->key > b->key;
}

static bool has_default(MsParams params) {
  for (uint32_t i = 0; i < params.len; i++) if (params.ptr[i]->def != NULL) return true;
  return false;
}

static void record_deferred(MsCheckProgram *program, MsDeferredBody body) {
  ms_deferred_body_list_push(&program->deferred_bodies, body);
  ms_method_key_list_push(&program->deferred_index,
                          (MsMethodKey){.key = node_key(body.module, body.node), .entry = (uint32_t)program->deferred_bodies.len - 1});
}

static void defer_function(MsCheckProgram *program, uint32_t module, MsDecl *decl, MsMethod *method) {
  MsFunc *func = method != NULL ? &method->func : &decl->u.fn;
  const uint32_t node = method != NULL ? method->id : decl->id;
  if ((func->body.len == 0 && func->lazy.end == 0) || func->external || func->bodiless) {
    if (has_default(func->params)) record_deferred(program, (MsDeferredBody){.module = module, .node = node, .decl = decl, .method = method, .defaults_only = true});
    return;
  }
  record_deferred(program, (MsDeferredBody){.module = module, .node = node, .decl = decl, .method = method, .body = func->body});
  func->body = (MsStmts){0};
  func->deferred = true;
}

const MsModule *ms_check_clone_for_deferral(MsCheckProgram *program, const MsModule *tree) {
  MsModule *copy = MS_ARENA_NEW(&program->arena, MsModule);
  *copy = *tree;
  copy->decls = MS_ARENA_NEW_ARRAY(&program->arena, MsDecl *, tree->ndecls ? tree->ndecls : 1);
  for (uint32_t i = 0; i < tree->ndecls; i++) {
    MsDecl *decl = tree->decls[i];
    if (decl->kind != MS_D_FN && decl->kind != MS_D_IMPL) { copy->decls[i] = decl; continue; }
    MsDecl *own = MS_ARENA_NEW(&program->arena, MsDecl);
    *own = *decl;
    if (decl->kind == MS_D_IMPL && decl->u.impl.methods.len > 0) {
      own->u.impl.methods.ptr = MS_ARENA_NEW_ARRAY(&program->arena, MsMethod *, decl->u.impl.methods.len);
      for (uint32_t at = 0; at < decl->u.impl.methods.len; at++) {
        own->u.impl.methods.ptr[at] = MS_ARENA_NEW(&program->arena, MsMethod);
        *own->u.impl.methods.ptr[at] = *decl->u.impl.methods.ptr[at];
      }
    }
    copy->decls[i] = own;
  }
  return copy;
}

static void defer_std_bodies(MsCheckProgram *program) {
  for (uint32_t m = program->user_modules; m < program->modules.len; m++) {
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      MsDecl *decl = (MsDecl *)(void *)tree->decls[i];
      if (decl->kind == MS_D_FN) defer_function(program, m, decl, NULL);
      if (decl->kind == MS_D_TYPE && has_default(decl->u.type.fields)) {
        record_deferred(program, (MsDeferredBody){.module = m, .node = decl->id, .decl = decl, .defaults_only = true});
      }
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) {
        defer_function(program, m, decl, decl->u.impl.methods.ptr[at]);
      }
    }
  }
  ms_sort((uint8_t *)program->deferred_index.ptr, program->deferred_index.len, sizeof(MsMethodKey), compare_keys, NULL);
}

enum { HOOK_COUNT = MS_HOOK_COUNT };

typedef struct Reach {
  MsCheckProgram *program;
  MsDeferredBodyList *queue;
  uint32_t module;
  uint8_t *typed;
  size_t typed_len, bindings, hook_count;
  MsName hooks[HOOK_COUNT];
  bool any_done;
} Reach;

static void reach_node(Reach *reach, uint32_t module, uint32_t node) {
  if (module < reach->program->user_modules || module >= reach->program->modules.len) return;
  const MsMethodKeyList *index = &reach->program->deferred_index;
  const uint64_t key = node_key(module, node);
  const size_t low = ms_method_key_lower_bound(index, key);
  if (low >= index->len || index->ptr[low].key != key) return;
  MsDeferredBody *entry = &reach->program->deferred_bodies.ptr[index->ptr[low].entry];
  if (entry->restored) return;
  entry->restored = true;
  if (!entry->defaults_only) {
    MsFunc *func = entry->method != NULL ? &entry->method->func : &entry->decl->u.fn;
    func->body = entry->body;
    if (func->lazy.end != 0) {
      MsDiag diag = {0};
      const MsBodyRange range = func->lazy;
      func->lazy = (MsBodyRange){0};
      if (!ms_parse_body(&reach->program->arena, reach->program->names, reach->program->modules.ptr[module].source, range, &func->body, &diag)) {
        ms_fatal(MS_FATAL_INVARIANT, "a bundled standard body does not parse (stale body index)");
      }
      entry->body = func->body;
    }
    func->deferred = false;
  }
  ms_deferred_body_list_push(reach->queue, *entry);
}

static void reach_target(void *ctx, uint32_t module, uint32_t node) { reach_node(ctx, module, node); }
static void reach_method(void *ctx, const MsMethodEntry *entry) { reach_node(ctx, entry->module, entry->source->id); }

static void reach_type(Reach *reach, MsTy ty) {
  MsCheckProgram *program = reach->program;
  if (ty == MS_TY_NONE || ty >= program->types.rows.len) return;
  if (ty >= reach->typed_len) {
    const size_t grown = program->types.rows.len + 64;
    reach->typed = ms_realloc(reach->typed, grown);
    __builtin_memset(reach->typed + reach->typed_len, 0, grown - reach->typed_len);
    reach->typed_len = grown;
  }
  if (reach->typed[ty] != 0) return;
  reach->typed[ty] = 1;
  if (ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE) {
    const uint32_t head = ms_check_method_head(program, ty);
    for (size_t hook = 0; hook < reach->hook_count; hook++) {
      ms_check_head_methods(program, reach->hooks[hook], head, !reach->any_done, reach_method, reach);
    }
    reach->any_done = true;
  }
  for (size_t i = 0; i < ms_ty_arg_count(&program->types, ty); i++) reach_type(reach, ms_ty_args(&program->types, ty)[i]);
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t i = 0; def != NULL && i < def->fields.len; i++) reach_type(reach, def->fields.ptr[i].ty);
  for (size_t i = 0; def != NULL && i < def->cases.len; i++) {
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) reach_type(reach, def->cases.ptr[i].fields.ptr[at].ty);
  }
}

static void reach_ref(Reach *reach, const MsRef *ref) {
  if (ref != NULL && ref->kind != MS_REF_NONE) reach_node(reach, ref->decl.module, ref->decl.node);
}

static void reach_expr(void *ctx, const MsExpr *expr) {
  Reach *reach = ctx;
  const MsFacts *facts = &reach->program->modules.ptr[reach->module].facts;
  if (expr->id >= facts->node_count) return;
  reach_ref(reach, ms_facts_ref(facts, expr->id));
  if (expr->kind == MS_E_CALL) {
    const MsCall *call = ms_facts_call(facts, expr->id);
    if (call != NULL) {
      reach_ref(reach, &call->callee);
      for (uint32_t at = 0; at < call->type_arg_count; at++) reach_type(reach, call->type_args[at]);
      ms_check_instantiation_targets(reach->program, call, reach_target, reach);
    }
  }
  reach_type(reach, ms_facts_type(facts, expr->id));
  const MsConversion *conv = ms_facts_conversion(facts, expr->id);
  if (conv != NULL && conv->kind == MS_CONV_INTERFACE_VIEW) ms_check_view_targets(reach->program, conv, reach_target, reach);
}

static void restore_reached(MsCheckProgram *program) {
  MsDeferredBodyList queue = {0};
  Reach reach = {.program = program, .queue = &queue};
  for (int hook = 0; hook < MS_HOOK_COUNT; hook++) {
    MsName name = MS_NAME_EMPTY;
    if (!ms_names_find(program->names, ms_span_of_text(ms_hook_name((MsHook)hook)), &name)) continue;
    for (size_t at = 0; at < program->deferred_bodies.len; at++) {
      if (program->deferred_bodies.ptr[at].method != NULL && program->deferred_bodies.ptr[at].method->func.name == name) {
        reach.hooks[reach.hook_count++] = name;
        break;
      }
    }
  }
  for (uint32_t m = 0; m < program->user_modules; m++) {
    reach.module = m;
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&(MsVisitor){.ctx = &reach, .expr = reach_expr}, tree->decls[i]);
  }
  const char *const roots[] = {
#define MS_HOOK_ITEM(text) text,
      MS_ROOT_FUNCTIONS(MS_HOOK_ITEM)
#undef MS_HOOK_ITEM
  };
  for (size_t i = 0; i < program->deferred_bodies.len; i++) {
    const MsDeferredBody *entry = &program->deferred_bodies.ptr[i];
    if (entry->method != NULL) continue;
    for (size_t at = 0; at < sizeof roots / sizeof roots[0]; at++) {
      if (ms_span_is_text(ms_names_span(program->names, entry->decl->u.fn.name), roots[at])) reach_node(&reach, entry->module, entry->node);
    }
  }
  do {
    while (queue.len > 0) {
      MsDeferredBody entry = queue.ptr[--queue.len];
      reach.module = entry.module;
      if (entry.decl->kind == MS_D_TYPE) { ms_walk_decl(&(MsVisitor){.ctx = &reach, .expr = reach_expr}, entry.decl); continue; }
      if (!entry.defaults_only) ms_check_deferred_body(program, entry.module, entry.decl, entry.method);
      const MsFunc *func = entry.method != NULL ? &entry.method->func : &entry.decl->u.fn;
      ms_walk_callable(&(MsVisitor){.ctx = &reach, .expr = reach_expr}, func->params, func->body);
    }
    for (; reach.bindings < program->bindings.len; reach.bindings++) reach_type(&reach, program->bindings.ptr[reach.bindings].ty);
  } while (queue.len > 0);
  ms_free(reach.typed);
  ms_deferred_body_list_free(&queue);
}

void ms_check_lazy_std_free(MsCheckProgram *program) {
  ms_deferred_body_list_free(&program->deferred_bodies);
  ms_method_key_list_free(&program->deferred_index);
}

/* ---- diagnostic ordering & message fixes ---- */

static uint32_t declaration_of(const MsCheckProgram *program, const MsCheckDiag *diag) {
  const MsModule *tree = program->modules.ptr[diag->module].tree;
  uint32_t found = 0;
  for (uint32_t i = 0; i < tree->ndecls; i++) if (tree->decls[i]->pos.offset <= diag->pos.offset) found = i + 1;
  const bool annotated_constant = found != 0 && tree->decls[found - 1]->kind == MS_D_CONST && tree->decls[found - 1]->u.konst.ty != NULL;
  return annotated_constant ? found + tree->ndecls : found;
}

static bool in_body(const MsCheckDiag *d) { return d->stage == MS_STAGE_SIDE || d->stage == MS_STAGE_WALK; }
static int64_t stage_rank(const MsCheckDiag *d) { return d->stage == MS_STAGE_IMPORTS ? -1 : d->stage == MS_STAGE_FINAL ? 2 : (in_body(d) ? 1 : 0); }

static int64_t compare_diags(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  const MsCheckProgram *program = (const MsCheckProgram *)__builtin_assume_aligned(env, _Alignof(MsCheckProgram));
  const MsCheckDiag *a = (const MsCheckDiag *)__builtin_assume_aligned(left, _Alignof(MsCheckDiag));
  const MsCheckDiag *b = (const MsCheckDiag *)__builtin_assume_aligned(right, _Alignof(MsCheckDiag));
  if (a->module != b->module) return (int64_t)a->module - (int64_t)b->module;
  if (stage_rank(a) != stage_rank(b)) return stage_rank(a) - stage_rank(b);
  if (!in_body(a)) return 0;
  const int64_t decl = (int64_t)declaration_of(program, a) - (int64_t)declaration_of(program, b);
  return decl != 0 ? decl : (a->ends_decl == b->ends_decl ? 0 : (a->ends_decl ? 1 : -1));
}

static uint32_t diag_slot(const MsCheckDiag *d) { return d->anchor != 0 ? d->anchor : d->pos.offset; }
static int64_t by_position(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsCheckDiag *a = (const MsCheckDiag *)__builtin_assume_aligned(left, _Alignof(MsCheckDiag));
  const MsCheckDiag *b = (const MsCheckDiag *)__builtin_assume_aligned(right, _Alignof(MsCheckDiag));
  return (int64_t)diag_slot(a) - (int64_t)diag_slot(b);
}

static void merge_group(MsCheckDiag *group, size_t count) {
  MsCheckDiagList side = {0}, walk = {0};
  for (size_t i = 0; i < count; i++) ms_check_diag_list_push(group[i].stage == MS_STAGE_SIDE ? &side : &walk, group[i]);
  ms_sort((uint8_t *)side.ptr, side.len, sizeof(MsCheckDiag), by_position, NULL);
  size_t next = 0, at = 0;
  for (size_t i = 0; i < walk.len; i++) {
    while (next < side.len && diag_slot(&side.ptr[next]) < walk.ptr[i].pos.offset) group[at++] = side.ptr[next++];
    group[at++] = walk.ptr[i];
  }
  while (next < side.len) group[at++] = side.ptr[next++];
  ms_check_diag_list_free(&side);
  ms_check_diag_list_free(&walk);
}

static MsSpan single_suggestion(MsSpan message) {
  static const char MARK[] = "; did you mean '";
  const size_t mark = sizeof(MARK) - 1;
  for (size_t at = 0; at + mark < message.len; at++) {
    if (__builtin_memcmp(message.ptr + at, MARK, mark) != 0) continue;
    const uint8_t *name = message.ptr + at + mark;
    const size_t room = message.len - at - mark;
    size_t len = 0;
    while (len < room && name[len] != '\'') len++;
    return len > 0 && len + 2 == room && name[len + 1] == '?' ? ms_span_of(name, len) : (MsSpan){0};
  }
  return (MsSpan){0};
}

static void finish_diagnostics(MsCheckProgram *program) {
  MsCheckDiag *all = program->diagnostics.ptr;
  const size_t total = program->diagnostics.len;
  ms_sort((uint8_t *)all, total, sizeof(MsCheckDiag), compare_diags, (uint8_t *)program);
  for (size_t start = 0; start < total;) {
    size_t end = start + 1;
    while (end < total && compare_diags((uint8_t *)program, (const uint8_t *)&all[start], (const uint8_t *)&all[end]) == 0) end++;
    if (in_body(&all[start]) && !all[start].ends_decl) merge_group(all + start, end - start);
    start = end;
  }
  size_t kept = 0;
  for (size_t i = 0; i < total; i++) {
    bool again = false;
    for (size_t b = 0; b < kept && !again; b++) {
      again = all[b].module == all[i].module && all[b].pos.offset == all[i].pos.offset && all[b].phase == all[i].phase &&
              ms_span_equal(ms_string_span(&all[b].message), ms_string_span(&all[i].message));
    }
    if (!again) all[kept++] = all[i];
  }
  program->diagnostics.len = kept;
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    MsCheckDiag *d = &program->diagnostics.ptr[i];
    const MsSpan source = program->modules.ptr[d->module].source, name = single_suggestion(ms_string_span(&d->message));
    if (d->has_fix || d->stage == MS_STAGE_IMPORTS || ms_span_starts_with_text(ms_string_span(&d->message), "unknown case ") ||
        name.len == 0 || d->pos.offset >= source.len) {
      continue;
    }
    size_t len = 0;
    while (d->pos.offset + len < source.len && (ms_ascii_is_alnum(source.ptr[d->pos.offset + len]) || source.ptr[d->pos.offset + len] == '_')) len++;
    if (len == 0) continue;
    d->has_fix = true;
    d->fix_pos = d->pos;
    d->fix_end = (MsPos){.line = d->pos.line, .column = d->pos.column + (uint32_t)len, .offset = d->pos.offset + (uint32_t)len};
    d->fix_text = ms_string_from_span(name);
  }
}

/* ---- driver entry point ---- */

void ms_check_graph_with(MsCheckProgram *program, MsNames *names, const MsGraph *graph, const MsCheckOptions *options) {
  const MsCheckOptions none = {0}, *opts = options != NULL ? options : &none;
  ms_check_program_init(program, names);
  program->std_cache = opts->cache;
  program->all_std = opts->all_std;
  program->lazy_std = opts->lazy_std;
  for (size_t i = 0; i < graph->count; i++) {
    const MsGraphModule *m = &graph->modules[i];
    const uint32_t added = ms_check_add_module(program, ms_names_intern(names, m->name), &m->syntax);
    program->modules.ptr[added].targets = m->targets;
    program->modules.ptr[added].source = m->source;
    program->modules.ptr[added].source_file = m->file;
    program->modules.ptr[added].generated = m->file != NULL && m->file->generated;
    program->modules.ptr[added].missing = m->missing;
    if (m->std_name.len != 0) {
      MsStrBuild id = ms_strbuild_new();
      ms_std_path(&id, m->std_name);
      program->modules.ptr[added].id = ms_names_intern(names, ms_strbuild_span(&id));
      ms_strbuild_free(&id);
    }
    for (size_t p = 0; p < graph->package_count; p++) {
      const MsGraphPackage *pkg = &graph->packages[p];
      const bool match = pkg->prefix.len > 0 && ms_span_starts_with(m->name, pkg->prefix) &&
                         (m->name.len == pkg->prefix.len || pkg->prefix.ptr[pkg->prefix.len - 1] == '/' || m->name.ptr[pkg->prefix.len] == '/');
      if (!pkg->member && match) {
        program->modules.ptr[added].from_package = true;
        program->modules.ptr[added].package_effect_count = pkg->effect_count;
        if (pkg->effect_count > 0) {
          MsSpan *copy = MS_ARENA_NEW_ARRAY(&program->arena, MsSpan, pkg->effect_count);
          for (size_t e = 0; e < pkg->effect_count; e++) copy[e] = ms_arena_copy(&program->arena, pkg->effects[e]);
          program->modules.ptr[added].package_effects = copy;
        }
        break;
      }
    }
  }
  program->user_modules = (uint32_t)program->modules.len;
  ms_check_load_std(program);
  for (uint32_t i = 0; i < program->modules.len; i++) ms_check_declare(program, i);
  ms_check_index_prelude(program);
  for (uint32_t i = 0; i < program->modules.len; i++) ms_check_bind_imports(program, i);
  for (uint32_t i = 0; i < program->modules.len; i++) if (!ms_check_is_user_module(program, i)) ms_check_type_variables(program, i);
  for (uint32_t i = 0; i < program->modules.len; i++) if (!ms_check_is_user_module(program, i)) ms_check_aliases(program, i);
  for (uint32_t i = 0; i < program->modules.len; i++) if (!ms_check_is_user_module(program, i)) ms_check_signatures(program, i);
  for (uint32_t i = 0; i < program->modules.len; i++) if (!ms_check_is_user_module(program, i)) ms_check_methods(program, i);
  for (uint32_t i = 0; i < program->user_modules; i++) {
    if (!ms_check_is_user_module(program, i)) continue;
    program->stage = MS_STAGE_IMPORTS;
    ms_check_report_imports(program, i, graph->modules[i].source);
    program->stage = MS_STAGE_DECLARATIONS;
    ms_check_type_variables(program, i);
    ms_check_aliases(program, i);
    ms_check_signatures(program, i);
    ms_check_methods(program, i);
    ms_check_constants(program, i);
    ms_check_exports(program, i);
    program->stage = MS_STAGE_SIDE;
    ms_check_mutation(program, i, graph->modules[i].source);
    ms_check_shadowing(program, i);
    const size_t before_names = program->diagnostics.len;
    ms_check_names(program, i);
    ms_check_defer(program, before_names);
    ms_check_returns(program, i);
    program->stage = MS_STAGE_DECLARATIONS;
  }
  // Every module's names resolve through the same scope walk, bundled ones included, so an unknown name never reaches lowering.
  // A lazily loaded bundled module is walked body by body as the checker reaches it (ms_check_deferred_body).
  for (uint32_t i = 0; i < program->modules.len; i++) {
    if (ms_check_is_user_module(program, i)) continue;
    const size_t before_names = program->diagnostics.len;
    if (!program->lazy_std || i < program->user_modules) {
      ms_check_names(program, i);
    } else {
      // Functions and methods are walked when reached; constants, tests, interface bodies, field defaults and external signatures are checked in place.
      const MsModule *tree = program->modules.ptr[i].tree;
      for (uint32_t at = 0; at < tree->ndecls; at++) {
        const MsDeclKind kind = (MsDeclKind)tree->decls[at]->kind;
        const bool bodiless = kind == MS_D_FN && tree->decls[at]->u.fn.external; // only parameter defaults to walk
        if (kind == MS_D_CONST || kind == MS_D_TEST || kind == MS_D_INTERFACE || kind == MS_D_TYPE || bodiless) ms_check_names_body(program, i, tree->decls[at], NULL);
      }
    }
    ms_check_defer(program, before_names);
  }
  program->stage = MS_STAGE_WALK;
  const MsModuleStore *store = opts->modules;
  if (store != NULL) store->begin(store->self, program);
  if (opts->lazy_std) defer_std_bodies(program);
  for (uint32_t i = 0; i < program->modules.len; i++) {
    const bool cached = store != NULL && i < program->user_modules;
    if (cached && store->try_load(store->self, program, i)) continue;
    const MsCheckMarks marks = {program->bindings.len, program->type_refs.len, program->pending_bounds.len,
                                program->diagnostics.len, program->ownership.len};
    ms_check_bodies(program, i, i < program->user_modules ? graph->modules[i].source : (MsSpan){0});
    if (cached) store->save(store->self, program, i, &marks);
  }
  if (store != NULL) store->end(store->self, opts->mod_keep_keys, opts->mod_any_stored);
  if (opts->lazy_std) restore_reached(program);
  ms_check_release_rest(program);
  ms_check_flush_pending_bounds(program);
  program->stage = MS_STAGE_FINAL;
  ms_check_finite_types(program);
  ms_check_finite_functions(program);
  program->stage = MS_STAGE_WALK;
  for (uint32_t i = 0; i < program->user_modules; i++) {
    if (!ms_check_is_user_module(program, i)) continue;
    const MsModule *tree = program->modules.ptr[i].tree;
    for (uint32_t at = 0; at < tree->ndecls; at++) ms_check_fallthrough(program, i, tree->decls[at]);
  }
  finish_diagnostics(program);
}
