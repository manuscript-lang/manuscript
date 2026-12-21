/* compiler/check/check.c: checker entry point, diagnostic ordering/fixes, facts, std cache, and lazy std bodies. */
#include "compiler/check/check_internal.h"
#include "base/alloc.h"
#include "base/chars.h"
#include "base/fatal.h"
#include "base/sort.h"
#include "compiler/check/methods.h"
#include "compiler/check/program.h"
#include "compiler/check/properties.h"
#include "compiler/project/project.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"
#include "abi/c_layout.h"

/* ---- module facts (facts.h) ---- */

void ms_facts_init(MsFacts *facts, MsArena *arena, uint32_t module, uint32_t node_count) {
  *facts = (MsFacts){.module = module, .node_count = node_count};
  if (node_count == 0) return;
  facts->types = MS_ARENA_NEW_ARRAY(arena, MsTy, node_count);
  facts->refs = MS_ARENA_NEW_ARRAY(arena, MsRef, node_count);
  facts->uses = MS_ARENA_NEW_ARRAY(arena, uint8_t, node_count);
  facts->result_borrows = MS_ARENA_NEW_ARRAY(arena, uint64_t, node_count);
}

void ms_facts_add_call(MsFacts *facts, const MsCall *call) { ms_call_list_push(&facts->calls, *call); }
void ms_facts_add_conversion(MsFacts *facts, const MsConversion *conversion) { ms_conversion_list_push(&facts->conversions, *conversion); }

static int64_t by_node(uint32_t l, uint32_t r) { return l < r ? -1 : l > r; }
static int64_t compare_calls(uint8_t *env, const uint8_t *a, const uint8_t *b) { (void)env; return by_node(((const MsCall *)(const void *)a)->node, ((const MsCall *)(const void *)b)->node); }
static int64_t compare_conversions(uint8_t *env, const uint8_t *a, const uint8_t *b) { (void)env; return by_node(((const MsConversion *)(const void *)a)->node, ((const MsConversion *)(const void *)b)->node); }

/* Sorts entries added since the last finish (stably) and merges them into earlier ones; returns whether all added entries followed. */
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
    __builtin_memmove(items + --out * size, left ? items + --l * size : copy + --r * size, size);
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
  const size_t first = appended && done != 0 ? done - 1 : 0; /* last earlier call may share its node with first added */
  size_t kept = first;
  for (size_t i = kept; i < facts->calls.len; i++) {
    if (i + 1 < facts->calls.len && facts->calls.ptr[i + 1].node == facts->calls.ptr[i].node) continue;
    facts->calls.ptr[kept++] = facts->calls.ptr[i];
  }
  facts->calls.len = kept;
  if (appended && done != 0) {
    for (size_t i = first; i < kept; i++) if (facts->calls.ptr[i].node < facts->node_count) facts->call_at[facts->calls.ptr[i].node] = (uint32_t)i + 1;
    facts->calls_indexed = kept;
  } else ms_facts_index_calls(facts);
  const size_t sorted = facts->conversions_indexed <= facts->conversions.len ? facts->conversions_indexed : 0;
  if (!merge_added((uint8_t *)(void *)facts->conversions.ptr, sorted, facts->conversions.len, sizeof(MsConversion), compare_conversions))
    facts->conversions_indexed = 0;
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
  for (size_t i = 0; i < facts->calls.len; i++) if (facts->calls.ptr[i].node < facts->node_count) facts->call_at[facts->calls.ptr[i].node] = (uint32_t)i + 1;
  facts->calls_indexed = facts->calls.len;
}

const MsCall *ms_facts_call(const MsFacts *facts, MsNode node) {
  if (facts->call_at != NULL && facts->calls.len == facts->calls_indexed && node < facts->node_count)
    return facts->call_at[node] != 0 ? &facts->calls.ptr[facts->call_at[node] - 1] : NULL;
  FIND_BY_NODE(&facts->calls, node);
}
const MsConversion *ms_facts_conversion(const MsFacts *facts, MsNode node) {
  if (facts->conversion_bits != NULL && facts->conversions.len == facts->conversions_indexed && node < facts->node_count &&
      (facts->conversion_bits[node / 64] >> (node % 64) & 1) == 0) return NULL;
  FIND_BY_NODE(&facts->conversions, node);
}
const MsConversion *ms_facts_conversion_of(const MsFacts *facts, MsNode node, MsConversionKind kind) {
  const MsConversion *last = ms_facts_conversion(facts, node);
  for (; last != NULL && last >= facts->conversions.ptr && last->node == node; last--) if (last->kind == kind) return last;
  return NULL;
}

/* ---- parsed standard-module cache (std_cache.h) ---- */

struct MsStdCache { MsNames names; MsArena arena; const MsModule **by_file; size_t by_file_len; };

MsStdCache *ms_std_cache_new(void) {
  MsStdCache *cache = ms_alloc_zeroed(sizeof *cache);
  ms_names_init(&cache->names); cache->arena = ms_arena_new();
  size_t count = 0;
  const MsStdSource *sources = ms_std_sources(&count);
  MsModule **trees = MS_ARENA_NEW_ARRAY(&cache->arena, MsModule *, count == 0 ? 1 : count);
  MsName *files = MS_ARENA_NEW_ARRAY(&cache->arena, MsName, count == 0 ? 1 : count);
  for (size_t i = 0; i < count; i++) {
    MsStrBuild path = ms_strbuild_new();
    ms_std_path(&path, sources[i].name);
    files[i] = ms_names_intern(&cache->names, ms_strbuild_span(&path));
    ms_strbuild_free(&path);
    MsModule *tree = MS_ARENA_NEW(&cache->arena, MsModule); MsDiag diag = {0};
    trees[i] = ms_parse(&cache->arena, &cache->names, sources[i].text, tree, &diag) ? tree : NULL;
  }
  cache->by_file_len = ms_names_count(&cache->names);
  cache->by_file = ms_alloc_zeroed(cache->by_file_len * sizeof *cache->by_file);
  for (size_t i = 0; i < count; i++) cache->by_file[files[i]] = trees[i];
  return cache;
}

void ms_std_cache_free(MsStdCache *cache) {
  if (cache == NULL) return;
  ms_free(cache->by_file); ms_arena_free(&cache->arena); ms_names_free(&cache->names); ms_free(cache);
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
static bool has_default(MsParams params) { for (uint32_t i = 0; i < params.len; i++) if (params.ptr[i]->def != NULL) return true; return false; }

static void record_deferred(MsCheckProgram *program, MsDeferredBody body) {
  ms_deferred_body_list_push(&program->deferred_bodies, body);
  ms_method_key_list_push(&program->deferred_index, (MsMethodKey){.key = node_key(body.module, body.node), .entry = (uint32_t)program->deferred_bodies.len - 1});
}

static void defer_function(MsCheckProgram *program, uint32_t module, MsDecl *decl, MsMethod *method) {
  MsFunc *func = method != NULL ? &method->func : &decl->u.fn;
  const uint32_t node = method != NULL ? method->id : decl->id;
  if ((func->body.len == 0 && func->lazy.end == 0) || func->external || func->bodiless) {
    if (has_default(func->params)) record_deferred(program, (MsDeferredBody){.module = module, .node = node, .decl = decl, .method = method, .defaults_only = true});
    return;
  }
  record_deferred(program, (MsDeferredBody){.module = module, .node = node, .decl = decl, .method = method, .body = func->body});
  func->body = (MsStmts){0}; func->deferred = true;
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
      if (decl->kind == MS_D_TYPE && has_default(decl->u.type.fields))
        record_deferred(program, (MsDeferredBody){.module = m, .node = decl->id, .decl = decl, .defaults_only = true});
      for (uint32_t at = 0; decl->kind == MS_D_IMPL && at < decl->u.impl.methods.len; at++) defer_function(program, m, decl, decl->u.impl.methods.ptr[at]);
    }
  }
  ms_sort((uint8_t *)program->deferred_index.ptr, program->deferred_index.len, sizeof(MsMethodKey), compare_keys, NULL);
}

typedef struct Reach {
  MsCheckProgram *program; MsDeferredBodyList *queue; uint32_t module; uint8_t *typed;
  size_t typed_len, bindings, hook_count; MsName hooks[MS_HOOK_COUNT]; bool any_done;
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
      MsDiag diag = {0}; const MsBodyRange range = func->lazy; func->lazy = (MsBodyRange){0};
      if (!ms_parse_body(&reach->program->arena, reach->program->names, reach->program->modules.ptr[module].source, range, &func->body, &diag))
        ms_fatal(MS_FATAL_INVARIANT, "a bundled standard body does not parse (stale body index)");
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
    for (size_t hook = 0; hook < reach->hook_count; hook++) ms_check_head_methods(program, reach->hooks[hook], head, !reach->any_done, reach_method, reach);
    reach->any_done = true;
  }
  for (size_t i = 0; i < ms_ty_arg_count(&program->types, ty); i++) reach_type(reach, ms_ty_args(&program->types, ty)[i]);
  const MsDef *def = ms_check_def_of(program, ty);
  for (size_t i = 0; def != NULL && i < def->fields.len; i++) reach_type(reach, def->fields.ptr[i].ty);
  for (size_t i = 0; def != NULL && i < def->cases.len; i++)
    for (size_t at = 0; at < def->cases.ptr[i].fields.len; at++) reach_type(reach, def->cases.ptr[i].fields.ptr[at].ty);
}

static void reach_ref(Reach *reach, const MsRef *ref) { if (ref != NULL && ref->kind != MS_REF_NONE) reach_node(reach, ref->decl.module, ref->decl.node); }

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
    for (size_t at = 0; at < program->deferred_bodies.len; at++)
      if (program->deferred_bodies.ptr[at].method != NULL && program->deferred_bodies.ptr[at].method->func.name == name) { reach.hooks[reach.hook_count++] = name; break; }
  }
  for (uint32_t m = 0; m < program->user_modules; m++) {
    reach.module = m;
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) ms_walk_decl(&(MsVisitor){.ctx = &reach, .expr = reach_expr}, tree->decls[i]);
  }
  static const char *const ROOTS[] = {
#define MS_HOOK_ITEM(text) text,
      MS_ROOT_FUNCTIONS(MS_HOOK_ITEM)
#undef MS_HOOK_ITEM
  };
  for (size_t i = 0; i < program->deferred_bodies.len; i++) {
    const MsDeferredBody *entry = &program->deferred_bodies.ptr[i];
    if (entry->method != NULL) continue;
    for (size_t at = 0; at < MS_COUNT_OF(ROOTS); at++) if (ms_check_name_is(program, entry->decl->u.fn.name, ROOTS[at])) reach_node(&reach, entry->module, entry->node);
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
  ms_free(reach.typed); ms_deferred_body_list_free(&queue);
}

void ms_check_lazy_std_free(MsCheckProgram *program) { ms_deferred_body_list_free(&program->deferred_bodies); ms_method_key_list_free(&program->deferred_index); }

/* ---- diagnostic ordering & message fixes ---- */

static int64_t stage_rank(const MsCheckDiag *d) { return d->stage == MS_STAGE_IMPORTS ? 0 : d->stage == MS_STAGE_DECLARATIONS ? 1 : d->stage == MS_STAGE_WALK ? 2 : 3; }

static int64_t compare_diags(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  const MsCheckDiag *a = (const MsCheckDiag *)__builtin_assume_aligned(left, _Alignof(MsCheckDiag));
  const MsCheckDiag *b = (const MsCheckDiag *)__builtin_assume_aligned(right, _Alignof(MsCheckDiag));
  if (a->module != b->module) return (int64_t)a->module - (int64_t)b->module;
  if (stage_rank(a) != stage_rank(b)) return stage_rank(a) - stage_rank(b);
  return a->stage == MS_STAGE_WALK ? (int64_t)a->pos.offset - (int64_t)b->pos.offset : 0;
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
  ms_sort((uint8_t *)all, total, sizeof(MsCheckDiag), compare_diags, NULL);
  size_t kept = 0;
  for (size_t i = 0; i < total; i++) {
    bool again = false;
    for (size_t b = 0; b < kept && !again; b++)
      again = all[b].module == all[i].module && all[b].pos.offset == all[i].pos.offset && all[b].phase == all[i].phase &&
              ms_span_equal(ms_string_span(&all[b].message), ms_string_span(&all[i].message));
    if (!again) all[kept++] = all[i];
  }
  program->diagnostics.len = kept;
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    MsCheckDiag *d = &program->diagnostics.ptr[i];
    const MsSpan source = program->modules.ptr[d->module].source, name = single_suggestion(ms_string_span(&d->message));
    if (d->has_fix || d->stage == MS_STAGE_IMPORTS || ms_span_starts_with_text(ms_string_span(&d->message), "unknown case ") ||
        name.len == 0 || d->pos.offset >= source.len) continue;
    size_t len = 0;
    while (d->pos.offset + len < source.len && (ms_ascii_is_alnum(source.ptr[d->pos.offset + len]) || source.ptr[d->pos.offset + len] == '_')) len++;
    if (len == 0) continue;
    d->has_fix = true; d->fix_pos = d->pos; d->fix_text = ms_string_from_span(name);
    d->fix_end = (MsPos){.line = d->pos.line, .column = d->pos.column + (uint32_t)len, .offset = d->pos.offset + (uint32_t)len};
  }
}

/* ---- driver entry point ---- */

void ms_check_graph_with(MsCheckProgram *program, MsNames *names, const MsGraph *graph, const MsCheckOptions *options) {
  const MsCheckOptions none = {0}, *opts = options != NULL ? options : &none;
  ms_check_program_init(program, names);
  program->std_cache = opts->cache; program->all_std = opts->all_std; program->lazy_std = opts->lazy_std;
  for (size_t i = 0; i < graph->count; i++) {
    const MsGraphModule *m = &graph->modules[i];
    const uint32_t added = ms_check_add_module(program, ms_names_intern(names, m->name), &m->syntax);
    MsModuleInfo *info = &program->modules.ptr[added];
    info->targets = m->targets; info->source = m->source; info->source_file = m->file;
    info->generated = m->file != NULL && m->file->generated; info->missing = m->missing;
    if (m->std_name.len != 0) {
      MsStrBuild id = ms_strbuild_new(); ms_std_path(&id, m->std_name);
      info->id = ms_names_intern(names, ms_strbuild_span(&id)); ms_strbuild_free(&id);
    }
    for (size_t p = 0; p < graph->package_count; p++) {
      const MsGraphPackage *pkg = &graph->packages[p];
      const bool match = pkg->prefix.len > 0 && ms_span_starts_with(m->name, pkg->prefix) &&
                         (m->name.len == pkg->prefix.len || pkg->prefix.ptr[pkg->prefix.len - 1] == '/' || m->name.ptr[pkg->prefix.len] == '/');
      if (!pkg->member && match) {
        info->from_package = true; info->package_effect_count = pkg->effect_count;
        if (pkg->effect_count > 0) {
          MsSpan *copy = MS_ARENA_NEW_ARRAY(&program->arena, MsSpan, pkg->effect_count);
          for (size_t e = 0; e < pkg->effect_count; e++) copy[e] = ms_arena_copy(&program->arena, pkg->effects[e]);
          info->package_effects = copy;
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
    program->stage = MS_STAGE_IMPORTS; ms_check_report_imports(program, i, graph->modules[i].source);
    program->stage = MS_STAGE_DECLARATIONS;
    ms_check_type_variables(program, i); ms_check_aliases(program, i); ms_check_signatures(program, i);
    ms_check_methods(program, i); ms_check_constants(program, i); ms_check_exports(program, i);
  }
  program->stage = MS_STAGE_WALK;
  if (opts->lazy_std) defer_std_bodies(program);
  for (uint32_t i = 0; i < program->modules.len; i++) {
    ms_check_bodies(program, i, i < program->user_modules ? graph->modules[i].source : (MsSpan){0});
  }
  if (opts->lazy_std) restore_reached(program);
  ms_check_flush_pending_bounds(program);
  program->stage = MS_STAGE_FINAL;
  ms_check_finite_types(program); ms_check_finite_functions(program);
  finish_diagnostics(program);
}

/* ---- reachable method targets ---- */

static const MsDef *target_contract_def(const MsCheckProgram *program, MsTy ty) {
  const MsTyRow *row = ms_ty_row(&program->types, ty);
  return row->kind == MS_TY_CONTRACT && row->def != 0 ? ms_defs_get(&program->defs, row->def) : NULL;
}

typedef struct TargetVisit { MsTargetFn visit; void *ctx; } TargetVisit;
static void visit_target(void *ctx, const MsMethodEntry *entry) { const TargetVisit *t = ctx; t->visit(t->ctx, entry->module, entry->source->id); }

void ms_check_method_targets(const MsCheckProgram *program, MsTy ty, MsName name, MsTargetFn visit, void *ctx) {
  if (ty != MS_TY_NONE && ms_ty_kind(&program->types, ty) != MS_TY_VARIABLE)
    ms_check_head_methods(program, name, ms_check_method_head(program, ty), true, visit_target, &(TargetVisit){visit, ctx});
}

static void target_implementors(const MsCheckProgram *program, const MsDef *contract, MsTy concrete, MsTargetFn visit, void *ctx) {
  for (size_t i = 0; contract != NULL && i < contract->operations.len; i++) ms_check_method_targets(program, concrete, contract->operations.ptr[i].name, visit, ctx);
}

static void cleanup_targets_walk(const MsCheckProgram *program, MsTy ty, MsName close, MsName drop, MsTargetFn visit, void *ctx) {
  if (ty == MS_TY_NONE) return;
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  if (row->kind == MS_TY_PRIMITIVE || row->kind == MS_TY_INVALID || row->kind == MS_TY_VARIABLE || row->kind == MS_TY_FUNCTION) return;
  if (row->builtin == (uint8_t)MS_BUILTIN_Ref || row->builtin == (uint8_t)MS_BUILTIN_Ptr ||
      row->builtin == (uint8_t)MS_BUILTIN_ConstPtr || row->builtin == (uint8_t)MS_BUILTIN_CFn) return;
  if (close != MS_NAME_EMPTY) ms_check_method_targets(program, ty, close, visit, ctx);
  if (drop != MS_NAME_EMPTY) ms_check_method_targets(program, ty, drop, visit, ctx);
  if ((row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE) && row->def != 0) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    if (def != NULL && def->symbol < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      if (sym->decl != NULL) visit(ctx, sym->module, sym->decl->id);
    }
  }
  for (size_t i = 0; i < row->arg_count; i++) cleanup_targets_walk(program, types->args_pool.ptr[row->args_at + i], close, drop, visit, ctx);
}

void ms_check_cleanup_targets(const MsCheckProgram *program, MsTy ty, MsTargetFn visit, void *ctx) {
  MsName close = MS_NAME_EMPTY, drop = MS_NAME_EMPTY;
  (void)ms_names_find(program->names, ms_span_of_text("close"), &close);
  (void)ms_names_find(program->names, ms_span_of_text("drop"), &drop);
  if (close == MS_NAME_EMPTY && drop == MS_NAME_EMPTY) return;
  cleanup_targets_walk(program, ty, close, drop, visit, ctx);
}

void ms_check_view_targets(const MsCheckProgram *program, const MsConversion *conversion, MsTargetFn visit, void *ctx) {
  target_implementors(program, target_contract_def(program, conversion->to), conversion->from, visit, ctx);
  ms_check_cleanup_targets(program, conversion->from, visit, ctx);
}

static void visit_bound_implementors(const MsCheckProgram *program, const MsCall *call, const MsTy *vars, size_t var_count, MsTargetFn visit, void *ctx) {
  for (uint32_t i = 0; i < call->type_arg_count && i < var_count; i++) {
    const MsTyRow *row = ms_ty_row(&program->types, vars[i]); const MsTy concrete = call->type_args[i];
    if (row->kind != MS_TY_VARIABLE || concrete == MS_TY_NONE) continue;
    const MsTyList *bounds = &program->types.variables.ptr[row->def].bounds;
    for (size_t b = 0; b < bounds->len; b++) target_implementors(program, target_contract_def(program, bounds->ptr[b]), concrete, visit, ctx);
  }
}

void ms_check_instantiation_targets(const MsCheckProgram *program, const MsCall *call, MsTargetFn visit, void *ctx) {
  if ((call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) || call->type_arg_count == 0) return;
  for (uint32_t i = 0; i < call->type_arg_count; i++) ms_check_cleanup_targets(program, call->type_args[i], visit, ctx);
  if (call->callee.kind == MS_REF_FUNCTION) {
    if (call->callee.decl.module < program->modules.len) {
      const MsModuleInfo *info = &program->modules.ptr[call->callee.decl.module];
      for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
        const MsSymbol *sym = &program->symbols.ptr[id];
        if (sym->decl != NULL && sym->decl->id == call->callee.decl.node) { visit_bound_implementors(program, call, program->symbol_vars.ptr + sym->var_at, sym->var_count, visit, ctx); break; }
      }
    }
    return;
  }
  const MsMethodEntry *method = ms_check_method_at(program, call->callee.decl.module, call->callee.decl.node);
  if (method != NULL) visit_bound_implementors(program, call, method->variables.ptr, method->variables.len, visit, ctx);
}

/* ---- C FFI, externs, and fixed arrays (formerly externs.c) ---- */

static const char *const CROSSES = "sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, and Lists of them";
static const char *const C_TAKES = ", which C cannot take; a C function takes sized numbers, Int, Float, Bool, Ptr and C structs (extern types with fields)";
enum { MAX_CALLBACK_PARAMS = 6, MAX_C_STRUCT_BYTES = 16 };

typedef struct Within { const MsDef *def; const struct Within *up; } Within;

static bool is_std_c_module(const Body *body, uint32_t mod) { return ms_check_name_is(body->program, body->program->modules.ptr[mod].id, "@std/c.ms"); }
static bool user_extern(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types; const MsDef *def = body_def(body, ty);
  return ms_ty_kind(t, ty) == MS_TY_NATIVE && ms_ty_arg_count(t, ty) == 0 && def != NULL && ms_check_is_user_module(body->program, body->program->symbols.ptr[def->symbol].module);
}
static bool is_nullable_ptr(const MsTyTable *t, MsTy ty) { const MsTy in = ms_ty_unwrap_nullable(t, ty); return in != MS_TY_NONE && body_is_raw_ptr(t, in); }
static MsTy ptr_pointee(const MsTyTable *t, MsTy ty) {
  const MsTy in = ms_ty_unwrap_nullable(t, ty);
  if (in != MS_TY_NONE && body_is_raw_ptr(t, in)) ty = in;
  return body_is_raw_ptr(t, ty) ? ms_ty_args(t, ty)[0] : MS_TY_NONE;
}
static bool c_scalar_value(const MsTyTable *t, MsTy ty) { const MsBuiltin b = ms_ty_builtin(t, ty); return ms_builtin_is_int(b) || ms_builtin_is_float(b) || b == MS_BUILTIN_Bool; }
static bool c_ptr_target_ok(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (ty == MS_TY_NONE) return false;
  if (ms_ty_is_invalid(t, ty) || ms_ty_kind(t, ty) == MS_TY_VARIABLE) return true;
  if (body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty)) return c_ptr_target_ok(body, ptr_pointee(t, ty));
  const MsDef *def = body_def(body, ty);
  const bool opaque = ms_ty_kind(t, ty) == MS_TY_NATIVE && ms_ty_arg_count(t, ty) == 0 && def != NULL && def->symbol != 0;
  return c_scalar_value(t, ty) || body_is_c_struct(body, ty) || opaque || ms_ty_is(t, ty, MS_BUILTIN_Void);
}
static bool has_nested_nonnull_ptr(const MsTyTable *t, MsTy ty) {
  const MsTy in = ptr_pointee(t, ty);
  return in != MS_TY_NONE && (body_is_raw_ptr(t, in) || has_nested_nonnull_ptr(t, in));
}
static bool c_value(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty)) return c_ptr_target_ok(body, ptr_pointee(t, ty));
  return ms_ty_is(t, ty, MS_BUILTIN_CFn) || c_scalar_value(t, ty);
}
static bool crosses_element(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  return c_value(body, ty) || ms_ty_is(t, ty, MS_BUILTIN_String) || ms_ty_is(t, ty, MS_BUILTIN_Bytes) || user_extern(body, ty);
}
static bool crosses_native(const Body *body, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (body_is_c_struct(body, ty)) return true;
  if (ms_ty_is(t, ty, MS_BUILTIN_List) && ms_ty_arg_count(t, ty) == 1) return crosses_element(body, ms_ty_args(t, ty)[0]);
  return crosses_element(body, ty);
}
static void append_c_type_name(const Body *body, MsStrBuild *out, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  if (body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty)) ms_ty_show(out, body->program->names, t, ty);
  else ms_strbuild_append(out, ms_check_span(body->program, ms_ty_row(t, ty)->name));
}
static void report_c_type(Body *body, MsPos pos, MsCode code, MsStrBuild *head, MsTy ty, const char *tail) {
  append_c_type_name(body, head, ty);
  ms_strbuild_append_text(head, tail);
  ms_check_report(body->program, body->module, pos, code, ms_strbuild_finish(head));
}
static void check_nested_ptr(Body *body, MsPos pos, MsTy ty) {
  const MsTyTable *t = &body->program->types;
  for (MsTy cur = ty, in; (in = ptr_pointee(t, cur)) != MS_TY_NONE; cur = in) {
    if (body_is_raw_ptr(t, in)) { body_reportf(body, pos, MS_CHECK_TYPE, "nested C pointer %T must be nullable; write %T? inside the pointer", ty, in); return; }
  }
}
static bool is_c_module_type(const Body *body, MsTy ty, const char *name) {
  const MsDef *def = body_def(body, ty);
  if (def == NULL || ms_ty_kind(&body->program->types, ty) != MS_TY_TYPE) return false;
  const MsSymbol *sym = &body->program->symbols.ptr[def->symbol];
  return is_std_c_module(body, sym->module) && ms_check_name_is(body->program, sym->name, name);
}
static bool is_c_module_wrapper(const Body *body, MsTy ty, MsTy *inner_out) {
  const MsTyTable *t = &body->program->types;
  if (ms_ty_arg_count(t, ty) != 1 || (!is_c_module_type(body, ty, "CErrno") && !is_c_module_type(body, ty, "CLastError"))) return false;
  if (inner_out != NULL) *inner_out = ms_ty_args(t, ty)[0];
  return true;
}

/* ---- C structs, unions and fixed-size arrays ---- */

bool body_is_c_struct(const Body *body, MsTy ty) {
  const MsDef *def = body_def(body, ty); uint32_t len = 0;
  if (ms_ty_array(&body->program->types, ty, &len, NULL)) return len > 0;
  return def != NULL && ms_ty_kind(&body->program->types, ty) == MS_TY_TYPE && def->symbol != 0 &&
         ms_check_decl_is_c_struct(body->program->symbols.ptr[def->symbol].decl);
}

static uint32_t c_size(const Body *body, MsTy ty, uint32_t *align, const Within *up) {
  const MsTyTable *t = &body->program->types;
  if (!body_is_c_struct(body, ty)) {
    if (!c_value(body, ty)) return 0;
    const MsBuiltin b = ms_ty_builtin(t, ty);
    *align = (b == MS_BUILTIN_Bool || b == MS_BUILTIN_Int8 || b == MS_BUILTIN_UInt8) ? 1
           : (b == MS_BUILTIN_Int16 || b == MS_BUILTIN_UInt16) ? 2
           : (b == MS_BUILTIN_Int32 || b == MS_BUILTIN_UInt32 || b == MS_BUILTIN_Float32) ? 4 : 8;
    return *align;
  }
  uint32_t len = 0; MsTy elem = MS_TY_NONE;
  if (ms_ty_array(t, ty, &len, &elem)) {
    uint32_t ea = 1; const uint32_t eb = c_size(body, elem, &ea, up);
    if (eb == 0) return 0;
    *align = ea; return eb * len;
  }
  const MsDef *def = body_def(body, ty);
  for (const Within *at = up; at != NULL; at = at->up) if (at->def == def) return 0;
  const Within here = {def, up};
  const MsDecl *decl = def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
  const bool is_u = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union;
  const bool is_p = decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.packed;
  AbiCAgg agg = abi_c_agg(is_u ? ABI_C_UNION : is_p ? ABI_C_PACKED : ABI_C_STRUCT);
  for (size_t i = 0; i < def->fields.len; i++) {
    uint32_t fa = 1; const uint32_t bytes = c_size(body, def->fields.ptr[i].ty, &fa, &here);
    if (bytes == 0) return 0;
    (void)abi_c_field(&agg, bytes, fa);
  }
  *align = agg.align; return abi_c_size(&agg);
}

static bool c_struct_holds(const Body *body, MsTy ty, const MsDef *target, const Within *up) {
  MsTy elem = MS_TY_NONE;
  if (ms_ty_array(&body->program->types, ty, NULL, &elem)) return c_struct_holds(body, elem, target, up);
  const MsDef *def = body_def(body, ty);
  if (def == NULL || !body_is_c_struct(body, ty)) return false;
  if (def == target) return true;
  for (const Within *at = up; at != NULL; at = at->up) if (at->def == def) return false;
  const Within here = {def, up};
  for (size_t i = 0; i < def->fields.len; i++) if (c_struct_holds(body, def->fields.ptr[i].ty, target, &here)) return true;
  return false;
}

MsTy body_c_array_list_literal(Body *body, const MsExpr *expr, MsTy expected) {
  uint32_t len = 0; MsTy elem = MS_TY_NONE;
  if (!body_c_array_info(body, expected, &len, &elem)) return MS_TY_NONE;
  if (expr->u.list.len != len && !body->quiet) body_reportf(body, expr->pos, MS_CHECK_TYPE, "fixed-size array %T expects %u elements, found %u", expected, len, expr->u.list.len);
  for (uint32_t i = 0; i < expr->u.list.len; i++) (void)body_expect(body, expr->u.list.ptr[i], elem, (Context){0});
  return expected;
}

bool body_c_array_call(Body *body, const MsExpr *call, MsTy *result) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_MEMBER) return false;
  const MsSpan mname = ms_check_span(body->program, callee->u.member.name);
  const bool is_len = ms_span_is_text(mname, "length"), is_set = ms_span_is_text(mname, MS_INDEX_SET);
  if (!is_len && !is_set) return false;
  MsTy elem = MS_TY_NONE;
  if (!body_c_array_info(body, body_quiet_expr(body, callee->u.member.left, MS_TY_NONE), NULL, &elem)) return false;
  (void)body_expr(body, callee->u.member.left, MS_TY_NONE);
  if (!is_set) {
    if (call->u.call.args.len != 0 && !body->quiet) body_reportf(body, call->pos, MS_CHECK_TYPE, "length() takes no arguments");
    *result = body_primitive(body, MS_BUILTIN_Int);
    return true;
  }
  if (!body->quiet) {
    const MsExpr *root = callee->u.member.left; MsExpr *container = NULL, *key = NULL;
    while (root != NULL) {
      if (root->kind == MS_E_MEMBER) root = root->u.member.left;
      else if (ms_expr_index(root, &container, &key)) root = container;
      else break;
    }
    const MsLocal *local = root != NULL && root->kind == MS_E_NAME ? body_find_local(body, root->u.sym) : NULL;
    if (local != NULL && !local->is_var) body_reportf(body, call->pos, MS_CODE(3060, 0), "cannot assign through immutable binding %N; declare it with 'var %N = ...'", local->name, local->name);
    else if (local == NULL) body_reportf(body, call->pos, MS_CHECK_TYPE, "cannot assign to element of a non-mutable fixed-size array");
  }
  if (call->u.call.args.len >= 2) {
    (void)body_expect(body, call->u.call.args.ptr[0].value, body_primitive(body, MS_BUILTIN_Int), (Context){0});
    (void)body_expect(body, call->u.call.args.ptr[1].value, elem, (Context){0});
  }
  *result = body_primitive(body, MS_BUILTIN_Void);
  return true;
}

bool body_array_fill(Body *body, const MsExpr *call, MsTy *result) {
  const MsExpr *callee = call->u.call.callee;
  if (callee->kind != MS_E_APPLY || callee->u.apply.types.len != 1 || callee->u.apply.types.ptr[0]->kind != MS_TYPE_ARRAY ||
      callee->u.apply.left->kind != MS_E_NAME) return false;
  MsTyList args = {0}; body_resolve_type_args(body, callee->u.apply.types.ptr, 1, &args);
  const MsTy array = args.len == 1 ? args.ptr[0] : MS_TY_NONE; ms_ty_list_free(&args);
  MsTy elem = MS_TY_NONE; *result = MS_TY_NONE;
  const bool simd = array != MS_TY_NONE && ms_ty_is(&body->program->types, array, MS_BUILTIN_Simd);
  if (simd) elem = ms_ty_args(&body->program->types, array)[0];
  if (array == MS_TY_NONE || (!simd && !ms_ty_array(&body->program->types, array, NULL, &elem))) return true;
  const MsArg *given_ptr = call->u.call.args.ptr; const uint32_t given_len = (uint32_t)call->u.call.args.len;
  const bool shaped = given_len == 1 && given_ptr[0].has_name && ms_check_name_is(body->program, given_ptr[0].name, "fill");
  if (!shaped && !body->quiet) body_reportf(body, call->pos, MS_CHECK_TYPE, "%T is built with one argument, `fill: value`", array);
  for (uint32_t i = 0; i < given_len; i++) (void)body_expect(body, given_ptr[i].value, elem, (Context){0});
  if (shaped && !simd && !ms_check_property(body->program, elem, MS_PROPERTY_CLONABLE) && !body->quiet) {
    body_reportf(body, call->pos, MS_CHECK_TYPE, "fill copies its value into every element, but %T cannot be cloned", elem);
  }
  body_set_type(body, callee->id, array);
  if (shaped) {
    MsCallArg *arg = MS_ARENA_NEW(&body->program->arena, MsCallArg);
    *arg = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, given_ptr[0].value->id}, .label = given_ptr[0].name, .flags = MS_PARAM_MOVE};
    ms_facts_add_call(body->facts, &(MsCall){.node = call->id, .callee_ty = array, .args = arg, .arg_count = 1, .constructor = true});
  }
  *result = array; return true;
}

void body_check_c_struct(Body *body, const MsDecl *decl, const MsSymbol *symbol) {
  const MsDef *def = symbol != NULL && symbol->ty != MS_TY_NONE ? body_def(body, symbol->ty) : NULL;
  if (def == NULL || body->quiet) return;
  if (decl->u.type.is_union && def->fields.len == 0) { body_reportf(body, decl->pos, MS_CHECK_TYPE, "extern union %N must have at least one field", decl->u.type.name); return; }
  const MsTyTable *t = &body->program->types;
  for (size_t i = 0; i < def->fields.len && i < decl->u.type.fields.len; i++) {
    const MsParam *af = decl->u.type.fields.ptr[i]; const MsTy field = def->fields.ptr[i].ty; MsTy checked = field;
    while (body_c_array_info(body, checked, NULL, &checked)) {}
    if (checked == MS_TY_NONE || ms_ty_is_invalid(t, checked)) continue;
    if (af->ty != NULL && af->ty->is_ref) {
      body_reportf(body, af->pos, MS_CHECK_TYPE, "field %N of C struct %N borrows its value, which C cannot hold; store the value by copy or through a Ptr", def->fields.ptr[i].name, decl->u.type.name);
    } else if (body_is_raw_ptr(t, checked)) {
      body_reportf(body, af->pos, MS_CHECK_TYPE, "field %N of C struct %N has non-null pointer type %T; zero-initialized C structs hold null, so write %T?", def->fields.ptr[i].name, decl->u.type.name, checked, checked);
    } else if (body_is_c_struct(body, field) && c_struct_holds(body, field, def, NULL)) {
      body_reportf(body, af->pos, MS_CHECK_TYPE, "C struct %N holds itself through field %N, so it would be infinitely large; hold the other struct through a Ptr", decl->u.type.name, def->fields.ptr[i].name);
    } else if (c_value(body, checked) || body_is_c_struct(body, checked)) check_nested_ptr(body, af->pos, checked);
    else {
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(body->program, &text, "field %N of C struct %N has type ", def->fields.ptr[i].name, decl->u.type.name);
      report_c_type(body, af->pos, MS_CHECK_TYPE, &text, checked, ", which C cannot hold; a C struct's fields are sized numbers, Int, Float, Bool, Ptr and other C structs (extern types with fields)");
    }
  }
}

/* ---- extern function checking ---- */

static void check_c_fn_slot(Body *body, MsPos pos, MsName fn_name, MsTy ty, MsSpan pname) {
  const MsTyTable *t = &body->program->types; uint32_t align = 1, bytes = 0;
  const MsCode code = pname.len != 0 ? MS_CODE(3000, 18) : MS_CHECK_TYPE;
  if (ty != MS_TY_NONE && body_is_c_struct(body, ty) && (bytes = c_size(body, ty, &align, NULL)) > MAX_C_STRUCT_BYTES) {
    MsStrBuild text = ms_strbuild_new();
    ms_check_appendf(body->program, &text, "extern fn %N %s", fn_name, pname.len != 0 ? "passes parameter" : "returns");
    if (pname.len != 0) ms_check_appendf(body->program, &text, " %S as", pname);
    ms_strbuild_append_text(&text, " C struct "); append_c_type_name(body, &text, ty);
    ms_strbuild_printf(&text, " by value, but it is %u bytes; a C struct crosses by value only up to %u bytes, and a bigger one goes through a Ptr[", bytes, MAX_C_STRUCT_BYTES);
    report_c_type(body, pos, code, &text, ty, "]");
  }
  if (ty != MS_TY_NONE && !(c_value(body, ty) || body_is_c_struct(body, ty) || user_extern(body, ty) || ms_ty_is(t, ty, MS_BUILTIN_Void))) {
    MsStrBuild text = ms_strbuild_new();
    if (pname.len != 0) ms_check_appendf(body->program, &text, "extern fn %N passes a C struct by value, so it is a C function, and its parameter %S has type ", fn_name, pname);
    else ms_check_appendf(body->program, &text, "extern fn %N passes a C struct by value, so it is a C function, and its result has type ", fn_name);
    report_c_type(body, pos, code, &text, ty, C_TAKES);
  }
}

static void check_result(Body *body, const MsFunc *func, MsTy result) {
  const MsTyTable *t = &body->program->types; const MsPos pos = func->result->pos;
  MsTy errno_inner = MS_TY_NONE;
  if (is_c_module_wrapper(body, result, &errno_inner)) {
    if (ms_ty_is(t, errno_inner, MS_BUILTIN_Void)) body_reportf(body, pos, MS_CHECK_TYPE, "extern result %T cannot wrap Void; wrap the C return value type instead", result);
    else if (body_is_raw_ptr(t, errno_inner)) body_reportf(body, pos, MS_CHECK_TYPE, "extern result has non-null pointer type %T; C may return null, so write %T?", errno_inner, errno_inner);
    else if (!c_value(body, errno_inner) && !body_is_c_struct(body, errno_inner)) body_reportf(body, pos, MS_CHECK_TYPE, "extern result %T wraps non-C type %T; CErrno and CLastError wrap sized numbers, Int, Float, Bool, nullable Ptr/ConstPtr, or C structs", result, errno_inner);
    else check_nested_ptr(body, pos, errno_inner);
    return;
  }
  if (body_is_raw_ptr(t, result)) { body_reportf(body, pos, MS_CHECK_TYPE, "extern result has non-null pointer type %T; C may return null, so write %T?", result, result); return; }
  const MsTy ok = ms_ty_unwrap_result(t, result);
  if (ok != MS_TY_NONE && ms_check_is_user_module(body->program, body->module)) {
    body_reportf(body, pos, MS_CHECK_TYPE, "an extern cannot return a result: C has no Error to return; return the C value (CErrno[%T] keeps errno) and build the Error in a Manuscript function that calls it", ok);
    return;
  }
  const MsTy check_ty = ok != MS_TY_NONE ? ok : result;
  const bool bad = ok != MS_TY_NONE ? (!ms_ty_is(t, ok, MS_BUILTIN_Void) && (!crosses_native(body, ok) || body_is_c_struct(body, ok)))
                                    : (!ms_ty_is(t, result, MS_BUILTIN_Void) && !crosses_native(body, result));
  if (bad) {
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_append_text(&text, ok != MS_TY_NONE ? "extern Result value has type " : "extern result has type ");
    append_c_type_name(body, &text, check_ty);
    ms_strbuild_printf(&text, ", which cannot cross the native boundary; %s %s, or Void", ok != MS_TY_NONE ? "an extern Result holds" : "an extern returns", CROSSES);
    ms_check_report(body->program, body->module, pos, MS_CHECK_TYPE, ms_strbuild_finish(&text));
  } else if (ok == MS_TY_NONE) check_nested_ptr(body, pos, result);
}

static void check_c_function(Body *body, const MsFunc *func, MsTy fn_ty) {
  const MsTyTable *t = &body->program->types; const size_t count = ms_ty_param_count(t, fn_ty);
  MsTy result = ms_ty_row(t, fn_ty)->result, errno_inner = MS_TY_NONE;
  if (result != MS_TY_NONE && is_c_module_wrapper(body, result, &errno_inner)) result = errno_inner;
  bool any = result != MS_TY_NONE && body_is_c_struct(body, result);
  for (size_t i = 0; i < count && !any; i++) any = body_is_c_struct(body, ms_ty_params(t, fn_ty)[i].ty);
  if (!any) return;
  for (uint32_t i = 0; i < func->params.len && i < count; i++) check_c_fn_slot(body, func->params.ptr[i]->pos, func->name, ms_ty_params(t, fn_ty)[i].ty, ms_check_span(body->program, func->params.ptr[i]->name));
  if (func->result != NULL) check_c_fn_slot(body, func->result->pos, func->name, result, (MsSpan){0});
}

void body_check_extern(Body *body, const MsDecl *decl, MsTy fn_ty) {
  const MsFunc *func = &decl->u.fn; const MsTyTable *t = &body->program->types;
  if (body->quiet || !ms_check_is_user_module(body->program, body->module)) return;
  const MsSpan name = ms_check_span(body->program, func->name);
  if (ms_span_starts_with_text(name, "msrt_") || ms_span_starts_with_text(name, "msstd_")) {
    body_reportf(body, decl->pos, MS_CHECK_TYPE, "extern fn %S names a runtime-internal symbol; msrt_ and msstd_ natives are reserved for bundled standard modules, so call the standard library instead", name);
  }
  if (func->type_params.len != 0) body_reportf(body, decl->pos, MS_CHECK_TYPE, "an extern fn cannot be generic; declare the concrete types the native symbol takes");
  const size_t count = ms_ty_param_count(t, fn_ty);
  for (uint32_t i = 0; i < func->params.len && i < count; i++) {
    const MsParam *p = func->params.ptr[i]; const MsTy ty = ms_ty_params(t, fn_ty)[i].ty; const MsSpan pname = ms_check_span(body->program, p->name);
    if (p->is_mutable) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S cannot be var; a native borrows its arguments", pname);
    else if ((p->moving && (ty == MS_TY_NONE || ms_ty_kind(t, ty) != MS_TY_FUNCTION)) || p->holding) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S cannot be %s; a native borrows its arguments", pname, p->moving ? "move" : "hold");
    else if (p->def != NULL && !p->implied_default) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S cannot have a default; the native symbol takes every argument", pname);
    else if (ty != MS_TY_NONE && ms_ty_kind(t, ty) == MS_TY_FUNCTION) {
      const MsTy r = ms_ty_row(t, ty)->result;
      bool ok = ms_ty_param_count(t, ty) <= MAX_CALLBACK_PARAMS && (r == MS_TY_NONE || ms_ty_is(t, r, MS_BUILTIN_Void) || (crosses_element(body, r) && !user_extern(body, r)));
      for (size_t a = 0; ok && a < ms_ty_param_count(t, ty); a++) ok = crosses_element(body, ms_ty_params(t, ty)[a].ty);
      if (!ok) body_reportf(body, p->pos, MS_CODE(3000, 18), "extern parameter %S has type %T, which cannot cross the native boundary; a function an extern takes has at most %zu parameters of sized numbers, Bool, String, Bytes or extern types this program declares, and returns a number, Bool, String, Bytes or Void", pname, ty, (size_t)MAX_CALLBACK_PARAMS);
    } else if (ty != MS_TY_NONE && !ms_ty_has_invalid(t, ty) && !crosses_native(body, ty)) {
      MsStrBuild text = ms_strbuild_new();
      ms_check_appendf(body->program, &text, "extern parameter %S has type ", pname);
      report_c_type(body, p->pos, MS_CODE(3000, 18), &text, ty, ", which cannot cross the native boundary; an extern takes sized numbers, Bool, String, Bytes, Ptr, extern types this program declares, Lists of them, and functions of them");
    } else if (ty != MS_TY_NONE) check_nested_ptr(body, p->pos, ty);
  }
  const MsTy result = ms_ty_row(t, fn_ty)->result;
  if (func->result != NULL && result != MS_TY_NONE && !ms_ty_has_invalid(t, result)) check_result(body, func, result);
  check_c_function(body, func, fn_ty);
}

/* ---- C pointers, variadic C calls & @std/c.ms checks ---- */

static bool c_pointee_ok(const Body *body, MsTy elem) {
  const MsTyTable *t = &body->program->types;
  return (c_value(body, elem) && !body_is_raw_ptr(t, elem) && !has_nested_nonnull_ptr(t, elem)) || body_is_c_struct(body, elem);
}

void body_check_ptr_access(Body *body, const MsExpr *callee, MsTy receiver) {
  const MsTyTable *t = &body->program->types;
  if (!body_is_raw_ptr(t, receiver)) return;
  const MsSpan op = ms_check_span(body->program, callee->u.member.name);
  const MsTy elem = ms_ty_args(t, receiver)[0];
  if (!(ms_span_is_text(op, "read") || ms_span_is_text(op, "write") || ms_span_is_text(op, "copy")) || c_pointee_ok(body, elem) ||
      (is_std_c_module(body, body->module) && ms_ty_kind(t, elem) == MS_TY_VARIABLE)) return;
  body_reportf(body, callee->pos, MS_CHECK_TYPE, "%s.%S needs a pointer to a C value or C struct (sized number, Int, Float, Bool, nullable Ptr/ConstPtr, or C struct), but %T points at %T",
               ms_ty_is(t, receiver, MS_BUILTIN_ConstPtr) ? "ConstPtr" : "Ptr", op, receiver, elem);
}

static const MsSymbol *symbol_for_decl(const Body *body, MsNodeRef decl) {
  const MsSymbolId id = ms_check_decl_symbol(body->program, decl.module, decl.node);
  return id != 0 ? &body->program->symbols.ptr[id] : NULL;
}

bool body_is_c_call(const Body *body, MsRef ref, bool c_fn) {
  if (c_fn) return true;
  const MsSymbol *sym = ref.kind == MS_REF_NATIVE ? symbol_for_decl(body, ref.decl) : NULL;
  return sym != NULL && sym->kind == MS_SYMBOL_FN && sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->u.fn.external;
}

const MsExpr *body_c_ptr_arg_root(const Body *body, MsRef ref, const MsExpr *expr, bool c_fn) {
  if (!body_is_c_call(body, ref, c_fn)) return NULL;
  const MsExpr *cur = expr;
  while (cur != NULL && cur->kind == MS_E_CALL) {
    const MsExpr *mc = cur->u.call.callee;
    if (mc->kind == MS_E_APPLY) mc = mc->u.apply.left;
    if (mc->kind != MS_E_MEMBER || !ms_check_name_is(body->program, mc->u.member.name, "as_const")) break;
    cur = mc->u.member.left;
  }
  return cur != NULL && cur->kind == MS_E_CALL ? cur : NULL;
}

bool body_is_c_memory(const Body *body, MsTy ty) { return is_c_module_type(body, ty, "CMemory"); }

static bool is_c_vararg_number(MsBuiltin b) { return (ms_builtin_is_int(b) && b != MS_BUILTIN_UInt) || ms_builtin_is_float(b); }

void body_extend_variadic(Body *body, const MsExpr *call, Target *target) {
  if (target->ref.kind != MS_REF_NATIVE) return;
  const MsSymbol *sym = symbol_for_decl(body, target->ref.decl);
  if (sym == NULL || sym->kind != MS_SYMBOL_FN || sym->decl == NULL || sym->decl->kind != MS_D_FN || !sym->decl->u.fn.external || !sym->decl->u.fn.variadic) return;
  MsTyTable *t = &body->program->types;
  const size_t fixed = ms_ty_param_count(t, target->sig); const uint32_t written = call->u.call.args.len;
  MsTyParamList params = {0};
  for (size_t at = 0; at < fixed; at++) ms_ty_param_list_push(&params, ms_ty_params(t, target->sig)[at]);
  for (uint32_t at = (uint32_t)fixed; at < written; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at]; MsTy ty = MS_TY_NONE; const size_t before = body->program->diagnostics.len;
    if (!arg->has_name) {
      const MsExpr *prev = body->c_ptr_arg;
      body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value, target->c_fn);
      ty = body_expr(body, arg->value, body_c_literal_type(body, arg->value));
      body->c_ptr_arg = prev;
      if ((ty == MS_TY_NONE || ms_ty_is_invalid(t, ty)) && body->program->diagnostics.len == before) {
        body_reportf(body, arg->value->pos, MS_CHECK_TYPE, "this variadic argument has no C type; give it one with a typed local, e.g. `x CInt := 1`, and pass that");
      }
      if (ty != MS_TY_NONE && !ms_ty_is_invalid(t, ty) && !(body_is_raw_ptr(t, ty) || is_nullable_ptr(t, ty) || is_c_vararg_number(ms_ty_builtin(t, ty)))) {
        body_reportf(body, arg->value->pos, MS_CHECK_TYPE, "variadic argument has type %T, which C does not pass through `...`; use a number (Int8 to Int64, UInt8 to UInt64, Float32, Float64) or a Ptr/ConstPtr", ty);
      }
    }
    ms_ty_param_list_push(&params, (MsTyParam){.name = ms_check_intern(body->program, "_"), .ty = ty, .flags = MS_PARAM_POSITIONAL});
  }
  if (written > fixed) target->sig = ms_ty_function(t, body->program->names, params.ptr, (uint32_t)params.len, ms_ty_result(t, target->sig), false);
  ms_ty_param_list_free(&params);
}

void body_check_c_signature(Body *body, MsPos pos, const char *name, MsTy fn_ty) {
  const MsTyTable *t = &body->program->types; const MsTyParam *params = ms_ty_params(t, fn_ty);
  for (size_t i = 0; i < ms_ty_param_count(t, fn_ty); i++) {
    if (!ms_ty_has_invalid(t, params[i].ty) && !c_value(body, params[i].ty)) {
      body_reportf(body, pos, MS_CODE(3000, 18), "`%s` parameter type %T is not a C value (a number, `Bool`, `Ptr`, or `ConstPtr`)", name, params[i].ty);
    }
  }
  const MsTy res = ms_ty_result(t, fn_ty);
  if (res != MS_TY_NONE && !ms_ty_has_invalid(t, res) && !ms_ty_is(t, res, MS_BUILTIN_Void) && !c_value(body, res)) {
    body_reportf(body, pos, MS_CHECK_TYPE, "`%s` result type %T is not a C value (a number, `Bool`, `Ptr`, `ConstPtr`, or `Void`)", name, res);
  }
}

void body_check_c_call(Body *body, const MsExpr *expr, MsRef ref, MsTy result, const MsTy *arg_tys, size_t arg_count, const MsTy *type_args, size_t type_arg_count) {
  if (body->quiet || (ref.kind != MS_REF_NATIVE && ref.kind != MS_REF_FUNCTION && ref.kind != MS_REF_TYPE)) return;
  const MsTyTable *t = &body->program->types;
  if (ref.kind == MS_REF_TYPE) {
    const MsDef *def = body_def(body, result);
    const MsDecl *decl = def != NULL && def->symbol != 0 ? body->program->symbols.ptr[def->symbol].decl : NULL;
    if (decl != NULL && decl->kind == MS_D_TYPE && decl->u.type.is_union) {
      if (expr->u.call.args.len > 1) body_reportf(body, expr->pos, MS_CHECK_TYPE, "extern union %N constructor takes at most one field; pass 0 arguments or one named field", decl->u.type.name);
      else if (expr->u.call.args.len == 1 && !expr->u.call.args.ptr[0].has_name) body_reportf(body, expr->u.call.args.ptr[0].value->pos, MS_CHECK_TYPE, "extern union %N constructor requires a named field, e.g. %N(field: value)", decl->u.type.name, decl->u.type.name);
    }
    return;
  }
  if (ref.owner != MS_TY_NONE && body_is_raw_ptr(t, ref.owner) && body_is_raw_ptr(t, result)) return;
  if (ref.owner != MS_TY_NONE && (is_c_module_type(body, ref.owner, "CStr") || is_c_module_type(body, ref.owner, "CWStr") || is_c_module_type(body, ref.owner, "CMemory"))) {
    const MsExpr *callee = expr->u.call.callee;
    if (callee->kind == MS_E_MEMBER && ms_check_name_is(body->program, callee->u.member.name, "pointer") && expr != body->c_ptr_arg) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "`.pointer()` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps");
    }
    return;
  }
  const MsSymbol *sym = symbol_for_decl(body, ref.decl);
  if (sym == NULL || !is_std_c_module(body, sym->module)) return;
  const MsSpan name = ms_check_span(body->program, sym->name);
  if (ms_span_is_text(name, "c_size") || ms_span_is_text(name, "c_align") || ms_span_is_text(name, "c_memory")) {
    if (type_arg_count >= 1 && type_args[0] != MS_TY_NONE && !ms_ty_has_invalid(t, type_args[0]) && ms_ty_kind(t, type_args[0]) != MS_TY_VARIABLE && !c_pointee_ok(body, type_args[0])) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "`%S` needs a C value or C struct, not %T", name, type_args[0]);
    }
    return;
  }
  if (ms_span_is_text(name, "c_fn")) {
    if (arg_count >= 1 && expr->u.call.args.len >= 1 && arg_tys[0] != MS_TY_NONE && !ms_ty_has_invalid(t, arg_tys[0])) {
      const MsExpr *v = expr->u.call.args.ptr[0].value;
      const MsSymbol *fsym = v->kind == MS_E_NAME && body_find_local(body, v->u.sym) == NULL ? body_find_symbol(body, v->u.sym) : NULL;
      if (fsym == NULL || fsym->decl == NULL || fsym->decl->kind != MS_D_FN || ms_ty_kind(t, arg_tys[0]) != MS_TY_FUNCTION) {
        body_reportf(body, expr->pos, MS_CHECK_TYPE, "`c_fn` needs a top-level function; C has no place to keep a closure's captures, so pass state through a `Ptr[Void]` argument");
      } else body_check_c_signature(body, expr->pos, "c_fn", arg_tys[0]);
    }
    return;
  }
  if (!body_is_c_function(body, sym)) return;
  const bool is_ptr = ms_span_is_text(name, "pointer_to") || ms_span_is_text(name, "const_pointer_to");
  const bool is_bytes = ms_span_is_text(name, "bytes_ptr"), is_list = ms_span_is_text(name, "list_ptr");
  if (!is_ptr && !is_bytes && !is_list) return;
  if (expr != body->c_ptr_arg) body_reportf(body, expr->pos, MS_CHECK_TYPE, "`%S` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps", name);
  if (is_ptr && arg_count >= 1 && arg_tys[0] != MS_TY_NONE && !ms_ty_has_invalid(t, arg_tys[0]) && !c_pointee_ok(body, arg_tys[0])) {
    body_reportf(body, expr->pos, MS_CHECK_TYPE, "`%S` needs a C value or C struct, not %T", name, arg_tys[0]);
  }
  if (is_list && arg_count >= 1 && ms_ty_is(t, arg_tys[0], MS_BUILTIN_List) && ms_ty_arg_count(t, arg_tys[0]) == 1) {
    const MsTy elem = ms_ty_args(t, arg_tys[0])[0];
    if (!ms_ty_has_invalid(t, elem) && (!c_value(body, elem) || body_is_raw_ptr(t, elem) || has_nested_nonnull_ptr(t, elem))) {
      body_reportf(body, expr->pos, MS_CHECK_TYPE, "`list_ptr` needs a List of C values (sized number, Int, Float, Bool, or nullable Ptr/ConstPtr), not %T", elem);
    }
  }
}

void body_report_c_value(Body *body, MsPos pos, MsSpan name) {
  body_reportf(body, pos, MS_CHECK_TYPE, "`%S` is an operation of @std/c.ms that compiles to machine instructions, not a function value; call it, or call it inside a closure", name);
}
bool body_is_c_function(const Body *body, const MsSymbol *symbol) {
  return symbol->kind == MS_SYMBOL_FN && symbol->decl != NULL && symbol->decl->kind == MS_D_FN && symbol->decl->u.fn.bodiless && is_std_c_module(body, symbol->module);
}
void body_check_c_construct(Body *body, MsPos pos, MsTy ty) {
  if ((body_is_raw_ptr(&body->program->types, ty) || user_extern(body, ty)) && !body->quiet) {
    body_reportf(body, pos, MS_CHECK_TYPE, "%N is a C pointer and has no constructor: an extern returns it, and null is a Ptr[T]?", ms_ty_row(&body->program->types, ty)->name);
  }
}
