/* compiler/check/mod_cache.c: canonical module API hashing and `.msmod` cache orchestration. */
#include "compiler/check/mod_cache.h"
#include "compiler/check/mod_cache_hash.h"

#include <stdio.h>

#include "base/alloc.h"
#include "base/clock.h"
#include "base/sha256.h"
#include "base/sort.h"

/* ---- memoized canonical MsTy hashing (for API fingerprints) ---- */

typedef struct TyHashMemo {
  uint8_t (*digests)[MS_SHA256_HEX_LEN];
  uint8_t *state; /* 0 = unset, 1 = active (cycle guard), 2 = cached */
  size_t len;
} TyHashMemo;

static void hash_ty(MsSha256 *h, TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program, MsTy ty) {
  if (ty == MS_TY_NONE || ty >= memo->len) {
    hash_u8(h, 0);
    return;
  }
  if (memo->state[ty] == 2) {
    ms_sha256_update(h, ms_span_of(memo->digests[ty], MS_SHA256_HEX_LEN));
    return;
  }
  if (memo->state[ty] == 1) {
    hash_u8(h, 0xFFu);
    return;
  }
  memo->state[ty] = 1;
  MsSha256 sub;
  ms_sha256_init(&sub);
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  hash_u8(&sub, (uint8_t)(row->kind + 1));
  hash_u8(&sub, row->builtin);
  switch ((MsTyKind)row->kind) {
  case MS_TY_INVALID:
  case MS_TY_PRIMITIVE:
    break;
  case MS_TY_VARIABLE:
    if (ty < index->var_addr_len && index->var_addrs[ty].origin != MS_VAR_NONE) {
      const MsVarAddr *va = &index->var_addrs[ty];
      hash_u8(&sub, va->origin);
      hash_name(&sub, program->names, program->modules.ptr[va->module].id);
      hash_name(&sub, program->names, va->name);
      hash_u32(&sub, va->sub);
      hash_u32(&sub, va->var_idx);
    } else {
      hash_name(&sub, program->names, row->name);
    }
    break;
  case MS_TY_FUNCTION:
    hash_u8(&sub, row->result_ref ? 1 : 0);
    hash_ty(&sub, memo, index, program, row->result);
    hash_u32(&sub, row->param_count);
    for (uint32_t i = 0; i < row->param_count; i++) {
      const MsTyParam *p = &ms_ty_params(types, ty)[i];
      hash_name(&sub, program->names, p->name);
      hash_u8(&sub, p->flags);
      hash_ty(&sub, memo, index, program, p->ty);
    }
    break;
  case MS_TY_TYPE:
  case MS_TY_ALTERNATIVE:
  case MS_TY_CONTRACT:
  case MS_TY_NATIVE:
    if (row->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, row->def);
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      hash_u8(&sub, 1);
      hash_name(&sub, program->names, program->modules.ptr[sym->module].id);
      hash_name(&sub, program->names, sym->name);
    } else {
      hash_u8(&sub, 0);
      hash_name(&sub, program->names, row->name);
      hash_name(&sub, program->names, row->id);
    }
    hash_u32(&sub, row->arg_count);
    for (uint32_t i = 0; i < row->arg_count; i++) {
      hash_ty(&sub, memo, index, program, ms_ty_args(types, ty)[i]);
    }
    break;
  }
  ms_sha256_finish_hex(&sub, memo->digests[ty]);
  memo->state[ty] = 2;
  ms_sha256_update(h, ms_span_of(memo->digests[ty], MS_SHA256_HEX_LEN));
}

static void hash_var_record(MsSha256 *h, TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program,
                            MsTy var_ty) {
  const MsTyRow *row = ms_ty_row(&program->types, var_ty);
  hash_name(h, program->names, row->name);
  const MsTyVariable *rec =
      row->kind == MS_TY_VARIABLE && row->def != 0 && row->def < program->types.variables.len
          ? &program->types.variables.ptr[row->def]
          : NULL;
  if (rec == NULL) {
    hash_u32(h, 0);
    hash_u8(h, 0);
    return;
  }
  hash_u32(h, (uint32_t)rec->bounds.len);
  for (size_t i = 0; i < rec->bounds.len; i++) {
    hash_ty(h, memo, index, program, rec->bounds.ptr[i]);
  }
  hash_ty(h, memo, index, program, rec->default_ty);
}

/* ---- index building ---- */

bool ms_mod_find_by_id(const MsModIndex *index, const MsCheckProgram *program, MsSpan id_span, uint32_t *out_module) {
  MsName id = 0;
  if (!ms_names_find(program->names, id_span, &id)) return false;
  const uint32_t *found = ms_scope_get(&index->mod_by_id, id);
  if (found == NULL || *found >= program->modules.len) return false;
  *out_module = *found;
  return true;
}

static uint64_t node_target_key(uint32_t module, uint32_t node) { return ((uint64_t)module << 32) | (uint64_t)node; }

static int64_t compare_node_target(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  MsNodeTarget a, b;
  __builtin_memcpy(&a, left, sizeof a);
  __builtin_memcpy(&b, right, sizeof b);
  if (a.key != b.key) return a.key < b.key ? -1 : 1;
  return (int64_t)a.tag - (int64_t)b.tag;
}

const MsNodeTarget *ms_mod_find_node_target(const MsModIndex *index, uint32_t module, uint32_t node,
                                            bool allow_default) {
  const uint64_t key = node_target_key(module, node);
  size_t lo = 0;
  size_t hi = index->node_target_len;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (index->node_targets[mid].key < key) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  for (size_t i = lo; i < index->node_target_len && index->node_targets[i].key == key; i++) {
    const bool is_def = index->node_targets[i].tag != MS_MOD_NREF_IFACE_OP;
    if (!is_def || allow_default) return &index->node_targets[i];
  }
  return NULL;
}

MS_LIST_DEFINE(NodeTargetList, node_target_list, MsNodeTarget)

static void collect_node_targets(MsModIndex *idx, const MsCheckProgram *program) {
  NodeTargetList list = {0};
  for (uint32_t m = 0; m < idx->module_count; m++) {
    const MsModuleInfo *info = &program->modules.ptr[m];
    const MsModule *tree = info->tree;
    for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
      const MsSymbol *sym = &program->symbols.ptr[sid];
      if (sym->module != m || sym->def == 0) continue;
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      for (uint32_t op = 0; op < def->operations.len; op++) {
        const MsNodeTarget t = {.key = node_target_key(def->operations.ptr[op].decl.file,
                                                       def->operations.ptr[op].decl.node),
                                .tag = MS_MOD_NREF_IFACE_OP,
                                .name = sym->name,
                                .a = op};
        node_target_list_push(&list, t);
      }
    }
    for (uint32_t d = 0; d < tree->ndecls; d++) {
      const MsDecl *decl = tree->decls[d];
      if (decl->kind == MS_D_FN) {
        for (uint32_t p = 0; p < decl->u.fn.params.len; p++) {
          if (decl->u.fn.params.ptr[p]->def != NULL) {
            node_target_list_push(&list, (MsNodeTarget){.key = node_target_key(m, decl->u.fn.params.ptr[p]->def->id),
                                                        .tag = MS_MOD_NREF_DEF_FN_PARAM,
                                                        .name = decl->u.fn.name,
                                                        .a = p});
          }
        }
      } else if (decl->kind == MS_D_TYPE) {
        for (uint32_t f = 0; f < decl->u.type.fields.len; f++) {
          if (decl->u.type.fields.ptr[f]->def != NULL) {
            node_target_list_push(&list, (MsNodeTarget){.key = node_target_key(m, decl->u.type.fields.ptr[f]->def->id),
                                                        .tag = MS_MOD_NREF_DEF_TYPE_FIELD,
                                                        .name = decl->u.type.name,
                                                        .a = f});
          }
        }
      } else if (decl->kind == MS_D_ENUM) {
        for (uint32_t c = 0; c < decl->u.enumeration.cases.len; c++) {
          const MsCase *kase = decl->u.enumeration.cases.ptr[c];
          for (uint32_t f = 0; f < kase->fields.len; f++) {
            if (kase->fields.ptr[f]->def != NULL) {
              node_target_list_push(&list, (MsNodeTarget){.key = node_target_key(m, kase->fields.ptr[f]->def->id),
                                                          .tag = MS_MOD_NREF_DEF_CASE_FIELD,
                                                          .name = decl->u.enumeration.name,
                                                          .a = c,
                                                          .b = f});
            }
          }
        }
      } else if (decl->kind == MS_D_INTERFACE) {
        for (uint32_t op = 0; op < decl->u.iface.methods.len; op++) {
          const MsParams params = decl->u.iface.methods.ptr[op]->func.params;
          for (uint32_t p = 0; p < params.len; p++) {
            if (params.ptr[p]->def != NULL) {
              node_target_list_push(&list, (MsNodeTarget){.key = node_target_key(m, params.ptr[p]->def->id),
                                                          .tag = MS_MOD_NREF_DEF_OP_PARAM,
                                                          .name = decl->u.iface.name,
                                                          .a = op,
                                                          .b = p});
            }
          }
        }
      }
    }
  }
  for (uint32_t gi = 0; gi < idx->method_count; gi++) {
    const MsMethodEntry *entry = &program->methods.ptr[gi];
    if (entry->source == NULL) continue;
    const MsParams params = entry->source->func.params;
    for (uint32_t p = 0; p < params.len; p++) {
      if (params.ptr[p]->def != NULL) {
        node_target_list_push(&list, (MsNodeTarget){.key = node_target_key(entry->module, params.ptr[p]->def->id),
                                                    .tag = MS_MOD_NREF_DEF_METHOD_PARAM,
                                                    .a = idx->method_ordinal[gi],
                                                    .b = p});
      }
    }
  }
  if (list.len > 1) {
    ms_sort((uint8_t *)list.ptr, list.len, sizeof *list.ptr, compare_node_target, NULL);
  }
  idx->node_targets = list.ptr;
  idx->node_target_len = list.len;
}

static void index_build(MsModIndex *idx, MsCheckProgram *program) {
  *idx = (MsModIndex){.module_count = (uint32_t)program->modules.len,
                      .method_count = (uint32_t)program->methods.len,
                      .var_addr_len = program->types.rows.len};
  (void)ms_check_decl_symbol(program, 0, 0);
  for (uint32_t m = 0; m < idx->module_count; m++) {
    ms_scope_put(&idx->mod_by_id, program->modules.ptr[m].id, m);
  }

  idx->fn_name = ms_names_intern(program->names, ms_span_of_text("fn"));
  const MsName inv_name = ms_names_intern(program->names, ms_span_of_text("<invalid>"));
  const MsTyDesc inv_desc = {.name = inv_name, .id = inv_name, .kind = MS_TY_INVALID};
  idx->invalid_ty = ms_ty_intern(&program->types, &inv_desc);
  for (uint32_t b = 1; b < MS_BUILTIN_COUNT; b++) {
    const char *text = ms_builtin_name((MsBuiltin)b);
    if (text == NULL) continue;
    const MsSpan sp = ms_span_of_text(text);
    const MsBuiltin prim = ms_builtin_primitive(sp);
    if (prim != (MsBuiltin)b) continue;
    const MsBuiltin canon =
        prim == MS_BUILTIN_Int64 ? MS_BUILTIN_Int : prim == MS_BUILTIN_Float64 ? MS_BUILTIN_Float : prim;
    const MsName name = ms_names_intern(program->names, ms_span_of_text(ms_builtin_name(canon)));
    const MsTyDesc desc = {.name = name, .id = name, .kind = MS_TY_PRIMITIVE, .builtin = canon};
    idx->primitives[b] = ms_ty_intern(&program->types, &desc);
  }

  idx->method_ordinal = ms_alloc_zeroed(((size_t)idx->method_count + 1) * sizeof *idx->method_ordinal);
  idx->mod_method_offsets = ms_alloc_zeroed(((size_t)idx->module_count + 1) * sizeof *idx->mod_method_offsets);
  idx->mod_methods = ms_alloc_zeroed(((size_t)idx->method_count + 1) * sizeof *idx->mod_methods);

  for (uint32_t i = 0; i < idx->method_count; i++) {
    const uint32_t m = program->methods.ptr[i].module;
    if (m < idx->module_count) idx->mod_method_offsets[m + 1]++;
  }
  for (uint32_t m = 0; m < idx->module_count; m++) {
    idx->mod_method_offsets[m + 1] += idx->mod_method_offsets[m];
  }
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
    for (uint32_t v = 0; v < sym->var_count; v++) {
      const MsTy ty = program->symbol_vars.ptr[sym->var_at + v];
      if (ty < idx->var_addr_len && idx->var_addrs[ty].origin == MS_VAR_NONE) {
        idx->var_addrs[ty] = (MsVarAddr){.origin = MS_VAR_SYMBOL, .module = sym->module, .name = sym->name, .var_idx = v};
      }
    }
    if (sym->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      for (uint32_t op = 0; op < def->operations.len; op++) {
        const MsTyList *vars = &def->operations.ptr[op].variables;
        for (uint32_t v = 0; v < vars->len; v++) {
          const MsTy ty = vars->ptr[v];
          if (ty < idx->var_addr_len && idx->var_addrs[ty].origin == MS_VAR_NONE) {
            idx->var_addrs[ty] =
                (MsVarAddr){.origin = MS_VAR_IFACE_OP, .module = sym->module, .name = sym->name, .sub = op, .var_idx = v};
          }
        }
      }
    }
  }
  for (uint32_t gi = 0; gi < idx->method_count; gi++) {
    const MsMethodEntry *entry = &program->methods.ptr[gi];
    const uint32_t ord = idx->method_ordinal[gi];
    for (uint32_t v = 0; v < entry->variables.len; v++) {
      const MsTy ty = entry->variables.ptr[v];
      if (ty < idx->var_addr_len && idx->var_addrs[ty].origin == MS_VAR_NONE) {
        idx->var_addrs[ty] = (MsVarAddr){.origin = MS_VAR_METHOD, .module = entry->module, .sub = ord, .var_idx = v};
      }
    }
  }
  collect_node_targets(idx, program);
}

static void index_free(MsModIndex *idx) {
  ms_scope_free(&idx->mod_by_id);
  ms_free(idx->method_ordinal);
  ms_free(idx->mod_method_offsets);
  ms_free(idx->mod_methods);
  ms_free(idx->var_addrs);
  ms_free(idx->node_targets);
  *idx = (MsModIndex){0};
}

/* ---- cycle detection & API hashing ---- */

static bool dfs_cycle(const MsCheckProgram *program, uint32_t m, uint8_t *color) {
  color[m] = 1;
  const MsModuleInfo *info = &program->modules.ptr[m];
  if (info->targets != NULL) {
    for (uint32_t i = 0; i < info->tree->nimports; i++) {
      const int32_t t = info->targets[i];
      if (t < 0 || (uint32_t)t >= program->user_modules) continue;
      if (color[t] == 1) return true;
      if (color[t] == 0 && dfs_cycle(program, (uint32_t)t, color)) return true;
    }
  }
  color[m] = 2;
  return false;
}

static bool has_import_cycle(const MsCheckProgram *program) {
  uint8_t *color = ms_alloc_zeroed(((size_t)program->user_modules + 1) * sizeof *color);
  bool cycle = false;
  for (uint32_t m = 0; m < program->user_modules && !cycle; m++) {
    if (color[m] == 0) cycle = dfs_cycle(program, m, color);
  }
  ms_free(color);
  return cycle;
}

/* Two hashes of what a module offers the others. `out_pub` covers what an importer can name: its imports, exported
 * symbols with their resolved types, and exported declaration headers; it keys only the modules that import it,
 * directly or through another. `out_glob` covers what every module sees whether or not it imports `m`: the `impl`
 * declarations and the registered methods, which resolve by receiver type; it keys every module. A private function
 * or constant is in neither. */
static void hash_module_api(TyHashMemo *memo, const MsModIndex *index, const MsCheckProgram *program, uint32_t m,
                            uint8_t out_pub[MS_SHA256_HEX_LEN], uint8_t out_glob[MS_SHA256_HEX_LEN],
                            bool *overflow) {
  const MsModuleInfo *info = &program->modules.ptr[m];
  MsSha256 h;
  MsSha256 g;
  ms_sha256_init(&h);
  ms_sha256_init(&g);
  hash_name(&h, program->names, info->id);
  hash_u8(&h, info->from_package ? 1 : 0);
  hash_u32(&h, (uint32_t)info->package_effect_count);
  for (size_t e = 0; e < info->package_effect_count; e++) {
    hash_span(&h, info->package_effects[e]);
  }

  /* 0. Imports (needed because constant initializers and default expressions resolve names in m's import scope). */
  const MsModule *tree = info->tree;
  hash_u32(&h, tree->nimports);
  for (uint32_t i = 0; i < tree->nimports; i++) {
    hash_name(&h, program->names, tree->imports[i].local);
    hash_name(&h, program->names, tree->imports[i].name);
    const int32_t t = info->targets != NULL ? info->targets[i] : -1;
    if (t >= 0 && (uint32_t)t < program->modules.len) {
      hash_u8(&h, 1);
      hash_name(&h, program->names, program->modules.ptr[t].id);
    } else {
      hash_u8(&h, 0);
      hash_span(&h, tree->imports[i].path);
    }
  }

  /* 1. The symbols of `m` an importer can reach, their resolved signatures, type vars, and nominal definitions: every
   * exported symbol, and every type and constant (exported or not: a field of a private type is readable through an
   * exported signature, and a type is hashed by name where it is used and by definition here; an exported constant's
   * type is inferred from an initializer that may name a private constant). Only a private function is unreachable. */
  uint32_t reachable = 0;
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *sym = &program->symbols.ptr[sid];
    reachable += (sym->exported || sym->def != 0 || sym->kind != MS_SYMBOL_FN) ? 1u : 0u;
  }
  hash_u32(&h, reachable);
  for (MsSymbolId sid = info->symbols_from; sid < info->symbols_to; sid++) {
    const MsSymbol *sym = &program->symbols.ptr[sid];
    if (!sym->exported && sym->def == 0 && sym->kind == MS_SYMBOL_FN) continue;
    hash_name(&h, program->names, sym->name);
    hash_u8(&h, (uint8_t)sym->kind);
    hash_u8(&h, (uint8_t)sym->native);
    hash_u8(&h, sym->exported ? 1 : 0);
    hash_ty(&h, memo, index, program, sym->ty);
    hash_u32(&h, sym->var_count);
    for (uint32_t v = 0; v < sym->var_count; v++) {
      hash_var_record(&h, memo, index, program, program->symbol_vars.ptr[sym->var_at + v]);
    }
    hash_u8(&h, sym->def != 0 ? 1 : 0);
    if (sym->def != 0) {
      const MsDef *def = ms_defs_get(&program->defs, sym->def);
      hash_u8(&h, (uint8_t)def->kind);
      hash_u32(&h, (uint32_t)def->fields.len);
      for (size_t f = 0; f < def->fields.len; f++) {
        hash_name(&h, program->names, def->fields.ptr[f].name);
        hash_ty(&h, memo, index, program, def->fields.ptr[f].ty);
      }
      hash_u32(&h, (uint32_t)def->cases.len);
      for (size_t c = 0; c < def->cases.len; c++) {
        hash_name(&h, program->names, def->cases.ptr[c].name);
        hash_u32(&h, (uint32_t)def->cases.ptr[c].fields.len);
        for (size_t f = 0; f < def->cases.ptr[c].fields.len; f++) {
          hash_name(&h, program->names, def->cases.ptr[c].fields.ptr[f].name);
          hash_ty(&h, memo, index, program, def->cases.ptr[c].fields.ptr[f].ty);
        }
      }
      hash_u32(&h, (uint32_t)def->operations.len);
      for (size_t op = 0; op < def->operations.len; op++) {
        const MsOperation *o = &def->operations.ptr[op];
        hash_name(&h, program->names, o->name);
        hash_ty(&h, memo, index, program, o->ty);
        hash_u32(&h, (uint32_t)o->variables.len);
        for (size_t v = 0; v < o->variables.len; v++) {
          hash_var_record(&h, memo, index, program, o->variables.ptr[v]);
        }
      }
    }
  }

  /* 2. Declaration headers, default expressions, and constant annotations/initializers (never fn/method/test bodies).
   * An importer reads the exported ones, every type and constant declaration, and no private function; an `impl` goes
   * to the hash every module sees. */
  for (uint32_t d = 0; d < tree->ndecls; d++) {
    const MsDecl *decl = tree->decls[d];
    const bool type_level = decl->kind == MS_D_TYPE || decl->kind == MS_D_ENUM || decl->kind == MS_D_INTERFACE;
    if (decl->kind != MS_D_IMPL && !type_level && decl->kind != MS_D_CONST && !decl->is_exported) continue;
    MsSha256 *t = decl->kind == MS_D_IMPL ? &g : &h;
    hash_u8(t, decl->kind);
    hash_u8(t, decl->is_exported ? 1 : 0);
    switch ((MsDeclKind)decl->kind) {
    case MS_D_FN:
      hash_name(t, program->names, decl->u.fn.name);
      hash_u8(t, (uint8_t)((decl->u.fn.external ? 1u : 0u) | (decl->u.fn.bodiless ? 2u : 0u)));
      ms_mod_hash_params_defaults(t, program->names, decl->u.fn.params, overflow);
      break;
    case MS_D_CONST:
      hash_name(t, program->names, decl->u.konst.name);
      ms_mod_hash_type_ref_ast(t, program->names, decl->u.konst.ty, 0, overflow);
      ms_mod_hash_expr_ast(t, program->names, decl->u.konst.value, 0, overflow);
      break;
    case MS_D_TYPE:
      hash_name(t, program->names, decl->u.type.name);
      hash_u8(t, (uint8_t)((decl->u.type.external ? 1u : 0u) | (decl->u.type.opaque ? 2u : 0u)));
      ms_mod_hash_params_defaults(t, program->names, decl->u.type.fields, overflow);
      break;
    case MS_D_ENUM:
      hash_name(t, program->names, decl->u.enumeration.name);
      hash_u8(t, decl->u.enumeration.opaque ? 1 : 0);
      hash_u32(t, decl->u.enumeration.cases.len);
      for (uint32_t c = 0; c < decl->u.enumeration.cases.len; c++) {
        hash_name(t, program->names, decl->u.enumeration.cases.ptr[c]->name);
        ms_mod_hash_params_defaults(t, program->names, decl->u.enumeration.cases.ptr[c]->fields, overflow);
      }
      break;
    case MS_D_INTERFACE:
      hash_name(t, program->names, decl->u.iface.name);
      hash_u32(t, decl->u.iface.methods.len);
      for (uint32_t op = 0; op < decl->u.iface.methods.len; op++) {
        const MsMethod *meth = decl->u.iface.methods.ptr[op];
        hash_name(t, program->names, meth->func.name);
        hash_u8(t, (uint8_t)((meth->mutating ? 1u : 0u) | (meth->consuming ? 2u : 0u) | (meth->holding ? 4u : 0u)));
        ms_mod_hash_params_defaults(t, program->names, meth->func.params, overflow);
      }
      break;
    case MS_D_IMPL:
      hash_u32(t, decl->u.impl.methods.len);
      for (uint32_t mi = 0; mi < decl->u.impl.methods.len; mi++) {
        const MsMethod *meth = decl->u.impl.methods.ptr[mi];
        const bool empty_body = meth->func.body.len == 0 && !meth->func.deferred;
        hash_name(t, program->names, meth->func.name);
        hash_u8(t, (uint8_t)((meth->mutating ? 1u : 0u) | (meth->consuming ? 2u : 0u) | (meth->holding ? 4u : 0u) |
                              (meth->func.external ? 8u : 0u) | (meth->func.bodiless ? 16u : 0u) |
                              (empty_body ? 32u : 0u)));
        ms_mod_hash_params_defaults(t, program->names, meth->func.params, overflow);
      }
      break;
    case MS_D_ALIAS:
    case MS_D_TEST:
      break;
    }
  }

  /* 3. Registered methods of `m`. */
  const uint32_t mfrom = index->mod_method_offsets[m];
  const uint32_t mto = index->mod_method_offsets[m + 1];
  hash_u32(&g, mto - mfrom);
  for (uint32_t mi = mfrom; mi < mto; mi++) {
    const MsMethodEntry *entry = &program->methods.ptr[index->mod_methods[mi]];
    hash_name(&g, program->names, entry->name);
    hash_ty(&g, memo, index, program, entry->receiver);
    hash_ty(&g, memo, index, program, entry->ty);
    hash_u32(&g, entry->shared);
    hash_u32(&g, (uint32_t)entry->variables.len);
    for (size_t v = 0; v < entry->variables.len; v++) {
      hash_var_record(&g, memo, index, program, entry->variables.ptr[v]);
    }
  }

  ms_sha256_finish_hex(&h, out_pub);
  ms_sha256_finish_hex(&g, out_glob);
}

typedef struct ModIdItem {
  uint32_t module;
  MsSpan id;
} ModIdItem;

static int64_t compare_mod_id(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  ModIdItem a, b;
  __builtin_memcpy(&a, left, sizeof a);
  __builtin_memcpy(&b, right, sizeof b);
  return ms_span_compare(a.id, b.id);
}

void ms_mod_cache_begin(MsModCache *mc, MsCheckProgram *program, MsCache *store, bool disabled) {
  *mc = (MsModCache){.store = store, .user_modules = program->user_modules};
  if (disabled || store == NULL || store->mode == MS_CACHE_OFF || program->all_std || program->user_modules == 0) {
    return;
  }
  for (uint32_t m = 0; m < program->user_modules; m++) {
    if (program->modules.ptr[m].missing) return;
  }
  if (has_import_cycle(program)) return;

  index_build(&mc->index, program);
  mc->keys = ms_alloc_zeroed((size_t)program->user_modules * sizeof *mc->keys);
  mc->eligible = ms_alloc_zeroed((size_t)program->user_modules * sizeof *mc->eligible);

  /* Mark modules eligible only when Phase 1 left 0 diagnostics and 0 deferred diagnostics for them. */
  for (uint32_t m = 0; m < program->user_modules; m++) {
    mc->eligible[m] = ms_check_is_user_module(program, m);
  }
  for (size_t i = 0; i < program->diagnostics.len; i++) {
    const uint32_t m = program->diagnostics.ptr[i].module;
    if (m < program->user_modules) mc->eligible[m] = false;
  }
  for (size_t i = 0; i < program->deferred.len; i++) {
    const uint32_t m = program->deferred.ptr[i].module;
    if (m < program->user_modules) mc->eligible[m] = false;
  }

  /* Compute per-module API hashes and combine into sorted program_api_hash. */
  TyHashMemo memo = {.len = program->types.rows.len};
  memo.digests = ms_alloc((memo.len + 1) * sizeof *memo.digests);
  memo.state = ms_alloc_zeroed((memo.len + 1) * sizeof *memo.state);

  uint8_t (*api_hashes)[MS_SHA256_HEX_LEN] = ms_alloc((size_t)program->user_modules * sizeof *api_hashes);
  uint8_t (*glob_hashes)[MS_SHA256_HEX_LEN] = ms_alloc((size_t)program->user_modules * sizeof *glob_hashes);
  ModIdItem *order = ms_alloc(program->modules.len * sizeof *order);
  bool overflow = false;
  for (uint32_t m = 0; m < program->user_modules && !overflow; m++) {
    hash_module_api(&memo, &mc->index, program, m, api_hashes[m], glob_hashes[m], &overflow);
    order[m] = (ModIdItem){.module = m, .id = ms_names_span(program->names, program->modules.ptr[m].id)};
  }
  ms_free(memo.digests);
  ms_free(memo.state);
  if (overflow) {
    ms_free(order);
    ms_free(api_hashes);
    ms_free(glob_hashes);
    index_free(&mc->index);
    ms_free(mc->keys);
    ms_free(mc->eligible);
    *mc = (MsModCache){0};
    return;
  }
  ms_sort((uint8_t *)order, program->user_modules, sizeof *order, compare_mod_id, NULL);

  /* What every module sees: all `impl`s and registered methods, and the names of the standard modules. */
  MsSha256 prog_api;
  ms_sha256_init(&prog_api);
  hash_u32(&prog_api, program->user_modules);
  for (uint32_t i = 0; i < program->user_modules; i++) {
    hash_span(&prog_api, order[i].id);
    ms_sha256_update(&prog_api, ms_span_of(glob_hashes[order[i].module], MS_SHA256_HEX_LEN));
  }
  const size_t std_count = program->modules.len - program->user_modules;
  for (size_t i = 0; i < std_count; i++) {
    const uint32_t m = program->user_modules + (uint32_t)i;
    order[i] = (ModIdItem){.module = m, .id = ms_names_span(program->names, program->modules.ptr[m].id)};
  }
  if (std_count > 1) {
    ms_sort((uint8_t *)order, std_count, sizeof *order, compare_mod_id, NULL);
  }
  hash_u32(&prog_api, (uint32_t)std_count);
  for (size_t i = 0; i < std_count; i++) {
    hash_span(&prog_api, order[i].id);
  }
  uint8_t program_api_hash[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&prog_api, program_api_hash);
  ms_free(order);
  ms_free(glob_hashes);

  /* The modules a module can read: its imports, directly and through each other, in id order. */
  const uint32_t nuser = program->user_modules;
  uint32_t *closure = ms_alloc(((size_t)nuser + 1) * sizeof *closure);
  uint32_t *stack = ms_alloc(((size_t)nuser + 1) * sizeof *stack);
  uint32_t *seen = ms_alloc_zeroed(((size_t)nuser + 1) * sizeof *seen); /* the module that last reached it, plus one */
  ModIdItem *by_id = ms_alloc(((size_t)nuser + 1) * sizeof *by_id);

  /* Derive each eligible module's 32-hex `.msmod` cache key. */
  for (uint32_t m = 0; m < program->user_modules; m++) {
    if (!mc->eligible[m]) continue;
    const MsModuleInfo *info = &program->modules.ptr[m];
    MsSha256 key_in;
    ms_sha256_init(&key_in);
    ms_sha256_update(&key_in, ms_span_of_text("MSMD_KEY_V4"));
    hash_span(&key_in, ms_string_span(&store->compiler_id));
    ms_sha256_update(&key_in, ms_span_of(program_api_hash, MS_SHA256_HEX_LEN));
    hash_u8(&key_in, program->lazy_std ? 1 : 0);
    hash_name(&key_in, program->names, info->id);
    hash_span(&key_in, info->source);
    hash_u8(&key_in, info->from_package ? 1 : 0);
    uint32_t nclosure = 0;
    uint32_t top = 0;
    seen[m] = m + 1;
    stack[top++] = m;
    while (top > 0) {
      const MsModuleInfo *cur = &program->modules.ptr[stack[--top]];
      for (uint32_t i = 0; cur->targets != NULL && i < cur->tree->nimports; i++) {
        const int32_t t = cur->targets[i];
        if (t < 0 || (uint32_t)t >= nuser || seen[t] == m + 1) continue;
        seen[t] = m + 1;
        closure[nclosure++] = (uint32_t)t;
        stack[top++] = (uint32_t)t;
      }
    }
    for (uint32_t i = 0; i < nclosure; i++) {
      by_id[i] = (ModIdItem){.module = closure[i], .id = ms_names_span(program->names, program->modules.ptr[closure[i]].id)};
    }
    if (nclosure > 1) ms_sort((uint8_t *)by_id, nclosure, sizeof *by_id, compare_mod_id, NULL);
    hash_u32(&key_in, nclosure);
    for (uint32_t i = 0; i < nclosure; i++) {
      hash_span(&key_in, by_id[i].id);
      ms_sha256_update(&key_in, ms_span_of(api_hashes[by_id[i].module], MS_SHA256_HEX_LEN));
    }
    hash_u32(&key_in, (uint32_t)info->package_effect_count);
    for (size_t e = 0; e < info->package_effect_count; e++) {
      hash_span(&key_in, info->package_effects[e]);
    }
    hash_u32(&key_in, info->tree->nimports);
    for (uint32_t i = 0; i < info->tree->nimports; i++) {
      const int32_t t = info->targets != NULL ? info->targets[i] : -1;
      if (t >= 0 && (uint32_t)t < program->modules.len) {
        hash_name(&key_in, program->names, program->modules.ptr[t].id);
      } else {
        hash_span(&key_in, info->tree->imports[i].path);
      }
    }
    uint8_t full_hex[MS_SHA256_HEX_LEN];
    ms_sha256_finish_hex(&key_in, full_hex);
    __builtin_memcpy(mc->keys[m], full_hex, MS_CACHE_KEY_LEN);
  }
  ms_free(closure);
  ms_free(stack);
  ms_free(seen);
  ms_free(by_id);
  ms_free(api_hashes);
  mc->active = true;
}

bool ms_mod_cache_try_load(MsModCache *mc, MsCheckProgram *program, uint32_t module) {
  if (!mc->active || module >= mc->user_modules || !mc->eligible[module]) return false;
  if (mc->store->mode != MS_CACHE_ON) return false;
  MsStrBuild raw = ms_strbuild_new();
  const MsSpan key = ms_span_of(mc->keys[module], MS_CACHE_KEY_LEN);
  const bool hit = ms_cache_mod_lookup(mc->store, key, &raw) &&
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
                     ownership_from, &encoded)) {
    ms_strbuild_free(&encoded);
    return;
  }
  const MsSpan key = ms_span_of(mc->keys[module], MS_CACHE_KEY_LEN);
  const MsSpan bytes = ms_strbuild_span(&encoded);
  if (mc->store->mode == MS_CACHE_VERIFY) {
    MsStrBuild why = ms_strbuild_new();
    if (!ms_cache_mod_verify_bytes(mc->store, key, bytes, &why)) {
      ms_check_report(program, module, (MsPos){.line = 1, .column = 1, .offset = 0}, MS_CHECK_TYPE,
                      ms_strbuild_finish(&why));
    } else {
      ms_strbuild_free(&why);
    }
  }
  if (mc->store->writable) {
    (void)ms_cache_mod_store(mc->store, key, bytes);
  }
  ms_strbuild_free(&encoded);
}

void ms_mod_cache_end(MsModCache *mc) {
  if (mc->active && mc->misses > 0 && mc->store != NULL && mc->store->writable) {
    MsSpan *keep = ms_alloc(((size_t)mc->user_modules + 1) * sizeof *keep);
    size_t keep_count = 0;
    for (uint32_t m = 0; m < mc->user_modules; m++) {
      if (mc->eligible[m]) keep[keep_count++] = ms_span_of(mc->keys[m], MS_CACHE_KEY_LEN);
    }
    ms_cache_prune(mc->store, keep, keep_count);
    ms_free(keep);
  }
  if (mc->active && ms_build_times_enabled() && (mc->hits > 0 || mc->misses > 0)) {
    (void)fprintf(stderr, "mod cache: %u hit, %u miss\n", mc->hits, mc->misses);
  }
  if (mc->active) {
    index_free(&mc->index);
    ms_free(mc->keys);
    ms_free(mc->eligible);
  }
  *mc = (MsModCache){0};
}
