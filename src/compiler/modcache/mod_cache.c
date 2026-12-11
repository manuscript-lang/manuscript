/* compiler/check/mod_cache.c: canonical module API hashing and `.msmod` cache orchestration. */
#include "compiler/modcache/modcache.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/sha256.h"
#include "base/sort.h"

void ms_modcache_id_scope(const MsCheckProgram *program, MsScope *out) {
  for (uint32_t m = 0; m < program->modules.len; m++) ms_scope_put(out, program->modules.ptr[m].id, m);
}

bool ms_modcache_find_module(const MsCheckProgram *program, const MsScope *by_id, MsSpan id_span, uint32_t *out_module) {
  MsName id = 0;
  if (!ms_names_find(program->names, id_span, &id)) return false;
  const uint32_t *found = ms_scope_get(by_id, id);
  if (found == NULL || *found >= program->modules.len) return false;
  *out_module = *found;
  return true;
}

static int64_t compare_mod_id(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  MsModIdItem a, b;
  __builtin_memcpy(&a, left, sizeof a);
  __builtin_memcpy(&b, right, sizeof b);
  return ms_span_compare(a.id, b.id);
}

void ms_modcache_hash_sorted(MsSha256 *h, MsModIdItem *items, size_t n, const uint8_t (*hashes)[64]) {
  if (n > 1) ms_sort((uint8_t *)items, n, sizeof *items, compare_mod_id, NULL);
  ms_sha256_u32(h, (uint32_t)n);
  for (size_t i = 0; i < n; i++) {
    ms_sha256_span(h, items[i].id);
    if (hashes != NULL) ms_sha256_update(h, ms_span_of(hashes[items[i].module], MS_SHA256_HEX_LEN));
  }
}

void ms_modcache_finish(MsCache *store, const char *label, uint32_t hits, uint32_t misses,
                           const uint8_t (*keys)[32], const bool *eligible, uint32_t nuser, bool defer_prune,
                           MsStrBuild *keep_keys_out, bool *any_stored_out, bool stored_now) {
  const bool stored = stored_now || (any_stored_out != NULL && *any_stored_out);
  if (any_stored_out != NULL && stored_now) *any_stored_out = true;
  MsStrBuild own = ms_strbuild_new(), *kept = keep_keys_out != NULL ? keep_keys_out : &own;
  for (uint32_t m = 0; m < nuser; m++) {
    if (eligible[m]) ms_strbuild_append(kept, ms_span_of(keys[m], MS_CACHE_KEY_LEN));
  }
  if (!defer_prune && stored && store != NULL && store->writable) {
    const MsSpan all = ms_strbuild_span(kept);
    const size_t nkeys = all.len / MS_CACHE_KEY_LEN;
    MsSpan *keep = ms_alloc((nkeys + 1) * sizeof *keep);
    for (size_t i = 0; i < nkeys; i++) keep[i] = ms_span_of(all.ptr + i * MS_CACHE_KEY_LEN, MS_CACHE_KEY_LEN);
    ms_cache_prune(store, keep, nkeys);
    ms_free(keep);
  }
  ms_strbuild_free(&own);
  if (ms_build_times_enabled() && (hits > 0 || misses > 0)) {
    (void)fprintf(stderr, "%s cache: %u hit, %u miss\n", label, hits, misses);
  }
}

static inline void hash_name(MsSha256 *h, const MsNames *names, MsName n) {
  if (n == MS_NAME_EMPTY) ms_sha256_u32(h, 0);
  else ms_sha256_span(h, ms_names_span(names, n));
}

static void hash_source_range(MsSha256 *h, MsSpan src, uint32_t start, uint32_t end, bool *bad) {
  if (start > end || end > src.len) { *bad = true; return; }
  ms_sha256_span(h, ms_span_of(src.ptr + start, (size_t)(end - start)));
}

/* Where a written type says `&`: the type table keeps it only for a whole result, but ownership also reads it on a
 * field (`items &List[T]`) and inside a result (`&T!`, `&T?`), so the key has to see it there too. */
static void hash_written_refs(MsSha256 *h, const MsTypeRef *t) {
  if (t == NULL) { ms_sha256_u8(h, 2); return; }
  ms_sha256_u8(h, t->is_ref ? 1 : 0);
  ms_sha256_u32(h, t->args.len);
  for (uint32_t i = 0; i < t->args.len; i++) hash_written_refs(h, t->args.ptr[i]);
}

static void hash_params_defaults(MsSha256 *h, const MsNames *names, MsSpan src, MsParams params, const MsTypeRef *result,
                                 bool *bad) {
  hash_written_refs(h, result);
  ms_sha256_u32(h, params.len);
  for (uint32_t i = 0; i < params.len; i++) {
    const MsParam *p = params.ptr[i];
    hash_name(h, names, p->name);
    ms_sha256_u8(h, (uint8_t)((p->is_mutable ? 1u : 0u) | (p->moving ? 2u : 0u) | (p->holding ? 4u : 0u) |
                              (p->implied_default ? 8u : 0u) | (p->def != NULL ? 16u : 0u)));
    hash_written_refs(h, p->ty);
    if (p->def != NULL) hash_source_range(h, src, p->pos.offset, p->def->end.offset, bad);
  }
}

typedef struct TyHashMemo {
  uint8_t (*digests)[MS_SHA256_HEX_LEN];
  uint8_t *state;
  size_t len;
} TyHashMemo;

static void hash_ty(MsSha256 *h, TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program, MsTy ty) {
  if (ty == MS_TY_NONE || ty >= memo->len) { ms_sha256_u8(h, 0); return; }
  if (memo->state[ty] == 2) { ms_sha256_update(h, ms_span_of(memo->digests[ty], MS_SHA256_HEX_LEN)); return; }
  if (memo->state[ty] == 1) { ms_sha256_u8(h, 0xFFu); return; }
  memo->state[ty] = 1;
  MsSha256 sub;
  ms_sha256_init(&sub);
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  ms_sha256_u8(&sub, (uint8_t)(row->kind + 1));
  ms_sha256_u8(&sub, row->builtin);
  switch ((MsTyKind)row->kind) {
  case MS_TY_INVALID: case MS_TY_PRIMITIVE: break;
  case MS_TY_VARIABLE:
    if (ty < index->var_addr_len && index->var_addrs[ty].origin != MS_VAR_NONE) {
      const MsVarAddr *va = &index->var_addrs[ty];
      ms_sha256_u8(&sub, va->origin);
      hash_name(&sub, program->names, program->modules.ptr[va->module].id);
      hash_name(&sub, program->names, va->name);
      ms_sha256_u32(&sub, va->sub);
      ms_sha256_u32(&sub, va->var_idx);
    } else hash_name(&sub, program->names, row->name);
    break;
  case MS_TY_FUNCTION:
    ms_sha256_u8(&sub, row->result_ref ? 1 : 0);
    hash_ty(&sub, memo, index, program, row->result);
    ms_sha256_u32(&sub, row->param_count);
    for (uint32_t i = 0; i < row->param_count; i++) {
      const MsTyParam *p = &ms_ty_params(types, ty)[i];
      hash_name(&sub, program->names, p->name);
      ms_sha256_u8(&sub, p->flags);
      hash_ty(&sub, memo, index, program, p->ty);
    }
    break;
  case MS_TY_TYPE: case MS_TY_ALTERNATIVE: case MS_TY_CONTRACT: case MS_TY_NATIVE:
    if (row->def != 0) {
      const MsSymbol *sym = &program->symbols.ptr[ms_defs_get(&program->defs, row->def)->symbol];
      ms_sha256_u8(&sub, 1);
      hash_name(&sub, program->names, program->modules.ptr[sym->module].id);
      hash_name(&sub, program->names, sym->name);
    } else {
      ms_sha256_u8(&sub, 0);
      hash_name(&sub, program->names, row->name);
      hash_name(&sub, program->names, row->id);
    }
    ms_sha256_u32(&sub, row->arg_count);
    for (uint32_t i = 0; i < row->arg_count; i++) hash_ty(&sub, memo, index, program, ms_ty_args(types, ty)[i]);
    break;
  }
  ms_sha256_finish_hex(&sub, memo->digests[ty]);
  memo->state[ty] = 2;
  ms_sha256_update(h, ms_span_of(memo->digests[ty], MS_SHA256_HEX_LEN));
}

static void hash_vars(MsSha256 *h, TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program,
                      const MsTy *vars, uint32_t n) {
  ms_sha256_u32(h, n);
  for (uint32_t v = 0; v < n; v++) {
    const MsTyRow *row = ms_ty_row(&program->types, vars[v]);
    hash_name(h, program->names, row->name);
    const MsTyVariable *rec = row->kind == MS_TY_VARIABLE && row->def != 0 && row->def < program->types.variables.len
                                  ? &program->types.variables.ptr[row->def] : NULL;
    if (rec == NULL) { ms_sha256_u32(h, 0); ms_sha256_u8(h, 0); continue; }
    ms_sha256_u32(h, (uint32_t)rec->bounds.len);
    for (size_t i = 0; i < rec->bounds.len; i++) hash_ty(h, memo, index, program, rec->bounds.ptr[i]);
    hash_ty(h, memo, index, program, rec->default_ty);
  }
}

static void hash_fields(MsSha256 *h, TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program,
                        MsTyParamList fields) {
  ms_sha256_u32(h, (uint32_t)fields.len);
  for (size_t f = 0; f < fields.len; f++) {
    hash_name(h, program->names, fields.ptr[f].name);
    hash_ty(h, memo, index, program, fields.ptr[f].ty);
  }
}

static uint64_t node_target_key(uint32_t module, uint32_t node) { return ((uint64_t)module << 32) | (uint64_t)node; }

static int64_t compare_node_target(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  MsNodeTarget a, b;
  __builtin_memcpy(&a, left, sizeof a);
  __builtin_memcpy(&b, right, sizeof b);
  return a.key != b.key ? (a.key < b.key ? -1 : 1) : (int64_t)a.tag - (int64_t)b.tag;
}

const MsNodeTarget *ms_mod_find_node_target(const MsModIndex *index, uint32_t module, uint32_t node, bool allow_default) {
  const uint64_t key = node_target_key(module, node);
  size_t lo = 0, hi = index->node_target_len;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (index->node_targets[mid].key < key) lo = mid + 1;
    else hi = mid;
  }
  for (size_t i = lo; i < index->node_target_len && index->node_targets[i].key == key; i++) {
    if (index->node_targets[i].tag == MS_MOD_NREF_IFACE_OP || allow_default) return &index->node_targets[i];
  }
  return NULL;
}

MS_LIST_DEFINE(NodeTargetList, node_target_list, MsNodeTarget)

static void push_param_defs(NodeTargetList *list, uint32_t mod, uint8_t tag, MsName name, uint32_t a, bool has_b, MsParams params) {
  for (uint32_t p = 0; p < params.len; p++) {
    if (params.ptr[p]->def == NULL) continue;
    node_target_list_push(list, (MsNodeTarget){.key = node_target_key(mod, params.ptr[p]->def->id),
                                               .tag = tag, .name = name, .a = has_b ? a : p, .b = has_b ? p : 0});
  }
}

static void register_vars(MsModIndex *idx, const MsTy *vars, size_t n, MsVarAddr base) {
  for (size_t v = 0; v < n; v++) {
    const MsTy ty = vars[v];
    if (ty < idx->var_addr_len && idx->var_addrs[ty].origin == MS_VAR_NONE) {
      base.var_idx = (uint32_t)v;
      idx->var_addrs[ty] = base;
    }
  }
}

static void index_build(MsModIndex *idx, MsCheckProgram *program) {
  *idx = (MsModIndex){.module_count = (uint32_t)program->modules.len,
                      .method_count = (uint32_t)program->methods.len, .var_addr_len = program->types.rows.len};
  (void)ms_check_decl_symbol(program, 0, 0);
  ms_modcache_id_scope(program, &idx->mod_by_id);
  idx->fn_name = ms_names_intern(program->names, ms_span_of_text("fn"));
  const MsName inv_name = ms_names_intern(program->names, ms_span_of_text("<invalid>"));
  idx->invalid_ty = ms_ty_intern(&program->types, &(MsTyDesc){.name = inv_name, .id = inv_name, .kind = MS_TY_INVALID});
  for (uint32_t b = 1; b < MS_BUILTIN_COUNT; b++) {
    const char *text = ms_builtin_name((MsBuiltin)b);
    if (text != NULL && ms_builtin_primitive(ms_span_of_text(text)) == (MsBuiltin)b) idx->primitives[b] = resolver_primitive(program, (MsBuiltin)b);
  }
  idx->method_ordinal = ms_alloc_zeroed(((size_t)idx->method_count + 1) * sizeof *idx->method_ordinal);
  idx->mod_method_offsets = ms_alloc_zeroed(((size_t)idx->module_count + 1) * sizeof *idx->mod_method_offsets);
  idx->mod_methods = ms_alloc_zeroed(((size_t)idx->method_count + 1) * sizeof *idx->mod_methods);
  for (uint32_t i = 0; i < idx->method_count; i++) {
    if (program->methods.ptr[i].module < idx->module_count) idx->mod_method_offsets[program->methods.ptr[i].module + 1]++;
  }
  for (uint32_t m = 0; m < idx->module_count; m++) idx->mod_method_offsets[m + 1] += idx->mod_method_offsets[m];
  uint32_t *cursor = ms_alloc_zeroed(((size_t)idx->module_count + 1) * sizeof *cursor);
  for (uint32_t i = 0; i < idx->method_count; i++) {
    const uint32_t m = program->methods.ptr[i].module;
    if (m >= idx->module_count) continue;
    const uint32_t ord = cursor[m]++;
    idx->method_ordinal[i] = ord;
    idx->mod_methods[idx->mod_method_offsets[m] + ord] = i;
  }
  ms_free(cursor);
  idx->var_addrs = ms_alloc_zeroed((idx->var_addr_len + 1) * sizeof *idx->var_addrs);
  for (size_t sid = 1; sid < program->symbols.len; sid++) {
    const MsSymbol *sym = &program->symbols.ptr[sid];
    register_vars(idx, sym->var_count > 0 ? program->symbol_vars.ptr + sym->var_at : NULL, sym->var_count,
                  (MsVarAddr){.origin = MS_VAR_SYMBOL, .module = sym->module, .name = sym->name});
    if (sym->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      for (uint32_t op = 0; op < def->operations.len; op++) {
        register_vars(idx, def->operations.ptr[op].variables.ptr, def->operations.ptr[op].variables.len,
                      (MsVarAddr){.origin = MS_VAR_IFACE_OP, .module = sym->module, .name = sym->name, .sub = op});
      }
    }
  }
  NodeTargetList list = {0};
  for (uint32_t m = 0; m < idx->module_count; m++) {
    const MsModuleInfo *info = &program->modules.ptr[m];
    const MsModule *tree = info->tree;
    for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
      const MsSymbol *sym = &program->symbols.ptr[sid];
      if (sym->module != m || sym->def == 0) continue;
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      for (uint32_t op = 0; op < def->operations.len; op++) {
        node_target_list_push(&list, (MsNodeTarget){.key = node_target_key(def->operations.ptr[op].decl.file, def->operations.ptr[op].decl.node),
                                                    .tag = MS_MOD_NREF_IFACE_OP, .name = sym->name, .a = op});
      }
    }
    for (uint32_t d = 0; d < tree->ndecls; d++) {
      const MsDecl *decl = tree->decls[d];
      if (decl->kind == MS_D_FN) push_param_defs(&list, m, MS_MOD_NREF_DEF_FN_PARAM, decl->u.fn.name, 0, false, decl->u.fn.params);
      else if (decl->kind == MS_D_TYPE) push_param_defs(&list, m, MS_MOD_NREF_DEF_TYPE_FIELD, decl->u.type.name, 0, false, decl->u.type.fields);
      else if (decl->kind == MS_D_ENUM) {
        for (uint32_t c = 0; c < decl->u.enumeration.cases.len; c++) {
          push_param_defs(&list, m, MS_MOD_NREF_DEF_CASE_FIELD, decl->u.enumeration.name, c, true, decl->u.enumeration.cases.ptr[c]->fields);
        }
      } else if (decl->kind == MS_D_INTERFACE) {
        for (uint32_t op = 0; op < decl->u.iface.methods.len; op++) {
          push_param_defs(&list, m, MS_MOD_NREF_DEF_OP_PARAM, decl->u.iface.name, op, true, decl->u.iface.methods.ptr[op]->func.params);
        }
      }
    }
  }
  for (uint32_t gi = 0; gi < idx->method_count; gi++) {
    const MsMethodEntry *entry = &program->methods.ptr[gi];
    register_vars(idx, entry->variables.ptr, entry->variables.len,
                  (MsVarAddr){.origin = MS_VAR_METHOD, .module = entry->module, .sub = idx->method_ordinal[gi]});
    if (entry->source != NULL) push_param_defs(&list, entry->module, MS_MOD_NREF_DEF_METHOD_PARAM, 0, idx->method_ordinal[gi], true, entry->source->func.params);
  }
  if (list.len > 1) ms_sort((uint8_t *)list.ptr, list.len, sizeof *list.ptr, compare_node_target, NULL);
  idx->node_targets = list.ptr;
  idx->node_target_len = list.len;
}

static void index_free(MsModIndex *idx) {
  ms_scope_free(&idx->mod_by_id);
  ms_free(idx->method_ordinal); ms_free(idx->mod_method_offsets); ms_free(idx->mod_methods);
  ms_free(idx->var_addrs); ms_free(idx->node_targets);
  *idx = (MsModIndex){0};
}

static bool dfs_cycle(const MsCheckProgram *program, uint32_t m, uint8_t *color) {
  color[m] = 1;
  const MsModuleInfo *info = &program->modules.ptr[m];
  for (uint32_t i = 0; info->targets != NULL && i < info->tree->nimports; i++) {
    const int32_t t = info->targets[i];
    if (t >= 0 && (uint32_t)t < program->user_modules && (color[t] == 1 || (color[t] == 0 && dfs_cycle(program, (uint32_t)t, color)))) return true;
  }
  color[m] = 2;
  return false;
}

static void hash_effects(MsSha256 *h, const MsModuleInfo *info) {
  ms_sha256_u32(h, (uint32_t)info->package_effect_count);
  for (size_t e = 0; e < info->package_effect_count; e++) ms_sha256_span(h, info->package_effects[e]);
}

static void hash_imports(MsSha256 *h, const MsCheckProgram *program, const MsModuleInfo *info, bool with_names) {
  const MsModule *tree = info->tree;
  ms_sha256_u32(h, tree->nimports);
  for (uint32_t i = 0; i < tree->nimports; i++) {
    if (with_names) { hash_name(h, program->names, tree->imports[i].local); hash_name(h, program->names, tree->imports[i].name); }
    const int32_t t = info->targets != NULL ? info->targets[i] : -1;
    if (t >= 0 && (uint32_t)t < program->modules.len) {
      if (with_names) ms_sha256_u8(h, 1);
      hash_name(h, program->names, program->modules.ptr[t].id);
    } else {
      if (with_names) ms_sha256_u8(h, 0);
      ms_sha256_span(h, tree->imports[i].path);
    }
  }
}

static void hash_module_api(TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program, uint32_t m,
                            uint8_t out_pub[MS_SHA256_HEX_LEN], uint8_t out_glob[MS_SHA256_HEX_LEN], bool *overflow) {
  const MsModuleInfo *info = &program->modules.ptr[m];
  const MsModule *tree = info->tree;
  MsSha256 h, g;
  ms_sha256_init(&h); ms_sha256_init(&g);
  hash_name(&h, program->names, info->id);
  ms_sha256_u8(&h, info->from_package ? 1 : 0);
  hash_effects(&h, info);
  hash_imports(&h, program, info, true);
  uint32_t reachable = 0;
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *s = &program->symbols.ptr[sid];
    reachable += (s->exported || s->def != 0 || s->kind != MS_SYMBOL_FN) ? 1u : 0u;
  }
  ms_sha256_u32(&h, reachable);
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *s = &program->symbols.ptr[sid];
    if (!s->exported && s->def == 0 && s->kind == MS_SYMBOL_FN) continue;
    hash_name(&h, program->names, s->name);
    ms_sha256_u8(&h, (uint8_t)s->kind); ms_sha256_u8(&h, (uint8_t)s->native); ms_sha256_u8(&h, s->exported ? 1 : 0);
    hash_ty(&h, memo, index, program, s->ty);
    hash_vars(&h, memo, index, program, s->var_count > 0 ? program->symbol_vars.ptr + s->var_at : NULL, s->var_count);
    ms_sha256_u8(&h, s->def != 0 ? 1 : 0);
    if (s->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, s->def);
      ms_sha256_u8(&h, (uint8_t)def->kind);
      hash_fields(&h, memo, index, program, def->fields);
      ms_sha256_u32(&h, (uint32_t)def->cases.len);
      for (size_t c = 0; c < def->cases.len; c++) { hash_name(&h, program->names, def->cases.ptr[c].name); hash_fields(&h, memo, index, program, def->cases.ptr[c].fields); }
      ms_sha256_u32(&h, (uint32_t)def->operations.len);
      for (size_t op = 0; op < def->operations.len; op++) {
        const MsOperation *o = &def->operations.ptr[op];
        hash_name(&h, program->names, o->name); hash_ty(&h, memo, index, program, o->ty);
        hash_vars(&h, memo, index, program, o->variables.ptr, (uint32_t)o->variables.len);
      }
    }
  }
  for (uint32_t d = 0; d < tree->ndecls; d++) {
    const MsDecl *decl = tree->decls[d];
    const bool type_level = decl->kind == MS_D_TYPE || decl->kind == MS_D_ENUM || decl->kind == MS_D_INTERFACE;
    if (decl->kind != MS_D_IMPL && !type_level && decl->kind != MS_D_CONST && !decl->is_exported) continue;
    MsSha256 *t = decl->kind == MS_D_IMPL ? &g : &h;
    ms_sha256_u8(t, decl->kind); ms_sha256_u8(t, decl->is_exported ? 1 : 0);
    switch ((MsDeclKind)decl->kind) {
    case MS_D_FN:
      hash_name(t, program->names, decl->u.fn.name);
      ms_sha256_u8(t, (uint8_t)((decl->u.fn.external ? 1u : 0u) | (decl->u.fn.bodiless ? 2u : 0u)));
      hash_params_defaults(t, program->names, info->source, decl->u.fn.params, decl->u.fn.result, overflow);
      break;
    case MS_D_CONST:
      hash_name(t, program->names, decl->u.konst.name);
      if (decl->u.konst.value != NULL) hash_source_range(t, info->source, decl->pos.offset, decl->u.konst.value->end.offset, overflow);
      else *overflow = true;
      break;
    case MS_D_TYPE:
      hash_name(t, program->names, decl->u.type.name);
      ms_sha256_u8(t, (uint8_t)((decl->u.type.external ? 1u : 0u) | (decl->u.type.opaque ? 2u : 0u)));
      hash_params_defaults(t, program->names, info->source, decl->u.type.fields, NULL, overflow);
      break;
    case MS_D_ENUM:
      hash_name(t, program->names, decl->u.enumeration.name);
      ms_sha256_u8(t, decl->u.enumeration.opaque ? 1 : 0);
      ms_sha256_u32(t, decl->u.enumeration.cases.len);
      for (uint32_t c = 0; c < decl->u.enumeration.cases.len; c++) {
        hash_name(t, program->names, decl->u.enumeration.cases.ptr[c]->name);
        hash_params_defaults(t, program->names, info->source, decl->u.enumeration.cases.ptr[c]->fields, NULL, overflow);
      }
      break;
    case MS_D_INTERFACE:
      hash_name(t, program->names, decl->u.iface.name);
      ms_sha256_u32(t, decl->u.iface.methods.len);
      for (uint32_t op = 0; op < decl->u.iface.methods.len; op++) {
        const MsMethod *meth = decl->u.iface.methods.ptr[op];
        hash_name(t, program->names, meth->func.name);
        ms_sha256_u8(t, (uint8_t)((meth->mutating ? 1u : 0u) | (meth->consuming ? 2u : 0u) | (meth->holding ? 4u : 0u)));
        hash_params_defaults(t, program->names, info->source, meth->func.params, meth->func.result, overflow);
      }
      break;
    case MS_D_IMPL:
      ms_sha256_u32(t, decl->u.impl.methods.len);
      for (uint32_t mi = 0; mi < decl->u.impl.methods.len; mi++) {
        const MsMethod *meth = decl->u.impl.methods.ptr[mi];
        const bool empty = meth->func.body.len == 0 && !meth->func.deferred;
        hash_name(t, program->names, meth->func.name);
        ms_sha256_u8(t, (uint8_t)((meth->mutating ? 1u : 0u) | (meth->consuming ? 2u : 0u) | (meth->holding ? 4u : 0u) |
                                  (meth->func.external ? 8u : 0u) | (meth->func.bodiless ? 16u : 0u) | (empty ? 32u : 0u)));
        hash_params_defaults(t, program->names, info->source, meth->func.params, meth->func.result, overflow);
      }
      break;
    case MS_D_ALIAS: case MS_D_TEST: break;
    }
  }
  const uint32_t mfrom = index->mod_method_offsets[m], mto = index->mod_method_offsets[m + 1];
  ms_sha256_u32(&g, mto - mfrom);
  for (uint32_t mi = mfrom; mi < mto; mi++) {
    const MsMethodEntry *e = &program->methods.ptr[index->mod_methods[mi]];
    hash_name(&g, program->names, e->name);
    hash_ty(&g, memo, index, program, e->receiver);
    hash_ty(&g, memo, index, program, e->ty);
    ms_sha256_u32(&g, e->shared);
    hash_vars(&g, memo, index, program, e->variables.ptr, (uint32_t)e->variables.len);
  }
  ms_sha256_finish_hex(&h, out_pub);
  ms_sha256_finish_hex(&g, out_glob);
}

void ms_mod_cache_begin(MsModCache *mc, MsCheckProgram *program, MsCache *store) {
  *mc = (MsModCache){.store = store, .user_modules = program->user_modules};
  if (store == NULL || store->mode == MS_CACHE_OFF || program->all_std || program->user_modules == 0) return;
  for (uint32_t m = 0; m < program->user_modules; m++) if (program->modules.ptr[m].missing) return;
  uint8_t *color = ms_alloc_zeroed(((size_t)program->user_modules + 1) * sizeof *color);
  bool cycle = false;
  for (uint32_t m = 0; m < program->user_modules && !cycle; m++) if (color[m] == 0) cycle = dfs_cycle(program, m, color);
  ms_free(color);
  if (cycle) return;

  index_build(&mc->index, program);
  mc->keys = ms_alloc_zeroed((size_t)program->user_modules * sizeof *mc->keys);
  mc->eligible = ms_alloc_zeroed((size_t)program->user_modules * sizeof *mc->eligible);
  for (uint32_t m = 0; m < program->user_modules; m++) mc->eligible[m] = ms_check_is_user_module(program, m);
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    if (program->diagnostics.ptr[i].module < program->user_modules) mc->eligible[program->diagnostics.ptr[i].module] = false;
  }
  for (size_t i = 0; i < program->deferred.len; i++) {
    if (program->deferred.ptr[i].module < program->user_modules) mc->eligible[program->deferred.ptr[i].module] = false;
  }
  TyHashMemo memo = {.len = program->types.rows.len};
  memo.digests = ms_alloc((memo.len + 1) * sizeof *memo.digests);
  memo.state = ms_alloc_zeroed((memo.len + 1) * sizeof *memo.state);
  uint8_t (*api_hashes)[MS_SHA256_HEX_LEN] = ms_alloc((size_t)program->user_modules * sizeof *api_hashes);
  uint8_t (*glob_hashes)[MS_SHA256_HEX_LEN] = ms_alloc((size_t)program->user_modules * sizeof *glob_hashes);
  MsModIdItem *order = ms_alloc(program->modules.len * sizeof *order);
  bool overflow = false;
  for (uint32_t m = 0; m < program->user_modules && !overflow; m++) {
    hash_module_api(&memo, &mc->index, program, m, api_hashes[m], glob_hashes[m], &overflow);
    order[m] = (MsModIdItem){.module = m, .id = ms_names_span(program->names, program->modules.ptr[m].id)};
  }
  ms_free(memo.digests); ms_free(memo.state);
  if (overflow) {
    ms_free(order); ms_free(api_hashes); ms_free(glob_hashes);
    index_free(&mc->index); ms_free(mc->keys); ms_free(mc->eligible);
    *mc = (MsModCache){0};
    return;
  }
  MsSha256 prog_api;
  ms_sha256_init(&prog_api);
  ms_modcache_hash_sorted(&prog_api, order, program->user_modules, (const uint8_t (*)[64])glob_hashes);
  const size_t std_count = program->modules.len - program->user_modules;
  for (size_t i = 0; i < std_count; i++) {
    const uint32_t m = program->user_modules + (uint32_t)i;
    order[i] = (MsModIdItem){.module = m, .id = ms_names_span(program->names, program->modules.ptr[m].id)};
  }
  ms_modcache_hash_sorted(&prog_api, order, std_count, NULL);
  uint8_t program_api_hash[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&prog_api, program_api_hash);
  ms_free(order); ms_free(glob_hashes);

  const uint32_t nuser = program->user_modules;
  uint32_t *stack = ms_alloc(((size_t)nuser + 1) * sizeof *stack), *seen = ms_alloc_zeroed(((size_t)nuser + 1) * sizeof *seen);
  MsModIdItem *by_id = ms_alloc(((size_t)nuser + 1) * sizeof *by_id);
  for (uint32_t m = 0; m < nuser; m++) {
    if (!mc->eligible[m]) continue;
    const MsModuleInfo *info = &program->modules.ptr[m];
    MsSha256 key_in;
    ms_sha256_init(&key_in);
    ms_sha256_update(&key_in, ms_span_of_text("MSMD_KEY_V6"));
    ms_sha256_span(&key_in, ms_string_span(&store->compiler_id));
    ms_sha256_update(&key_in, ms_span_of(program_api_hash, MS_SHA256_HEX_LEN));
    ms_sha256_u8(&key_in, program->lazy_std ? 1 : 0);
    hash_name(&key_in, program->names, info->id);
    ms_sha256_update(&key_in, ms_span_of(ms_source_file_digest(info->source_file), MS_SHA256_HEX_LEN));
    ms_sha256_u8(&key_in, info->from_package ? 1 : 0);
    uint32_t nclosure = 0, top = 0;
    seen[m] = m + 1;
    stack[top++] = m;
    while (top > 0) {
      const MsModuleInfo *cur = &program->modules.ptr[stack[--top]];
      for (uint32_t i = 0; cur->targets != NULL && i < cur->tree->nimports; i++) {
        const int32_t t = cur->targets[i];
        if (t < 0 || (uint32_t)t >= nuser || seen[t] == m + 1) continue;
        seen[t] = m + 1;
        by_id[nclosure++] = (MsModIdItem){.module = (uint32_t)t, .id = ms_names_span(program->names, program->modules.ptr[t].id)};
        stack[top++] = (uint32_t)t;
      }
    }
    ms_modcache_hash_sorted(&key_in, by_id, nclosure, (const uint8_t (*)[64])api_hashes);
    hash_effects(&key_in, info);
    hash_imports(&key_in, program, info, false);
    uint8_t full_hex[MS_SHA256_HEX_LEN];
    ms_sha256_finish_hex(&key_in, full_hex);
    __builtin_memcpy(mc->keys[m], full_hex, MS_CACHE_KEY_LEN);
    __builtin_memcpy(program->modules.ptr[m].mod_key, full_hex, MS_CACHE_KEY_LEN);
    program->modules.ptr[m].has_mod_key = true;
  }
  ms_free(stack); ms_free(seen); ms_free(by_id); ms_free(api_hashes);
  mc->active = true;
}

bool ms_mod_cache_try_load(MsModCache *mc, MsCheckProgram *program, uint32_t module) {
  if (!mc->active || module >= mc->user_modules || !mc->eligible[module] || mc->store->mode != MS_CACHE_ON) return false;
  MsStrBuild raw = ms_strbuild_new();
  const bool hit = ms_cache_mod_lookup(mc->store, ms_span_of(mc->keys[module], MS_CACHE_KEY_LEN), &raw) &&
                   ms_mod_decode(&mc->index, program, module, ms_strbuild_span(&raw));
  ms_strbuild_free(&raw);
  if (hit) mc->hits++;
  return hit;
}

void ms_mod_cache_save(MsModCache *mc, MsCheckProgram *program, uint32_t module, size_t bindings_from,
                       size_t type_refs_from, size_t pending_bounds_from, size_t diags_from, size_t ownership_from) {
  if (!mc->active || module >= mc->user_modules || !mc->eligible[module]) return;
  mc->misses++;
  MsStrBuild encoded = ms_strbuild_new();
  if (!ms_mod_encode(&mc->index, program, module, bindings_from, type_refs_from, pending_bounds_from, diags_from,
                     ownership_from, &encoded)) { ms_strbuild_free(&encoded); return; }
  const MsSpan key = ms_span_of(mc->keys[module], MS_CACHE_KEY_LEN), bytes = ms_strbuild_span(&encoded);
  if (mc->store->mode == MS_CACHE_VERIFY) {
    MsStrBuild why = ms_strbuild_new();
    if (!ms_cache_mod_verify_bytes(mc->store, key, bytes, &why)) {
      ms_check_report(program, module, (MsPos){.line = 1, .column = 1, .offset = 0}, MS_CHECK_TYPE, ms_strbuild_finish(&why));
    } else ms_strbuild_free(&why);
  }
  if (mc->store->writable) (void)ms_cache_mod_store(mc->store, key, bytes);
  ms_strbuild_free(&encoded);
}

void ms_mod_cache_end(MsModCache *mc, MsStrBuild *keep_keys_out, bool *any_stored_out) {
  if (mc->active) {
    ms_modcache_finish(mc->store, "mod", mc->hits, mc->misses, (const uint8_t (*)[32])mc->keys, mc->eligible,
                          mc->user_modules, true, keep_keys_out, any_stored_out, mc->misses > 0);
    index_free(&mc->index); ms_free(mc->keys); ms_free(mc->eligible);
  }
  *mc = (MsModCache){0};
}

/* ---- the MsModuleStore the checker is given ---- */

static void store_begin(void *self, MsCheckProgram *program) {
  MsModuleCache *mc = self;
  ms_mod_cache_begin(&mc->state, program, mc->cache);
}

static bool store_try_load(void *self, MsCheckProgram *program, uint32_t module) {
  return ms_mod_cache_try_load(&((MsModuleCache *)self)->state, program, module);
}

static void store_save(void *self, MsCheckProgram *program, uint32_t module, const MsCheckMarks *marks) {
  ms_mod_cache_save(&((MsModuleCache *)self)->state, program, module, marks->bindings, marks->type_refs,
                    marks->pending_bounds, marks->diagnostics, marks->ownership);
}

static void store_end(void *self, MsStrBuild *keep_keys, bool *any_stored) {
  ms_mod_cache_end(&((MsModuleCache *)self)->state, keep_keys, any_stored);
}

void ms_modcache_open(MsModuleCache *out, MsCache *cache) {
  *out = (MsModuleCache){.store = {.self = out, .begin = store_begin, .try_load = store_try_load, .save = store_save,
                                   .end = store_end},
                         .cache = cache};
}
