/* compiler/lower/lower_file.c: independent per-file lowering, module-qualified vtable/symbol hashes,
 * and cross-module generic-body / ret_borrowed dependency hashes for cache-before-lower Debug builds. */
#include "compiler/lower/lower_internal.h"

#include "base/alloc.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"

static void hash_u8(MsSha256 *ctx, uint8_t v) { ms_sha256_update(ctx, ms_span_of(&v, 1)); }

static void hash_u32(MsSha256 *ctx, uint32_t v) {
  const uint8_t b[4] = {(uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24)};
  ms_sha256_update(ctx, ms_span_of(b, 4));
}

static void hash_span(MsSha256 *ctx, MsSpan s) {
  hash_u32(ctx, (uint32_t)s.len);
  if (s.len > 0) ms_sha256_update(ctx, s);
}

static uint64_t hex16_to_u64(const uint8_t hex[16]) {
  uint64_t acc = 0;
  for (unsigned i = 0; i < 16; i++) {
    const uint8_t c = hex[i];
    const uint64_t nib = (c >= '0' && c <= '9') ? (uint64_t)(c - '0') : (uint64_t)(c - 'a' + 10);
    acc = (acc << 4) | nib;
  }
  return acc;
}

/* Recursively hashes `ty` with full module qualification so nominal types with the same unqualified name in
 * different modules (`a.Item` vs `b.Item`) never collide. */
static void hash_qual_type(const MsCheckProgram *program, MsTy ty, MsSha256 *ctx) {
  if (ty == MS_TY_NONE) {
    hash_u8(ctx, 0);
    return;
  }
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  hash_u8(ctx, 1);
  hash_u8(ctx, row->kind);
  hash_u8(ctx, row->builtin);
  hash_u8(ctx, row->result_ref ? 1 : 0);
  const bool has_def =
      row->def != 0 && (row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE ||
                        row->kind == MS_TY_CONTRACT || row->kind == MS_TY_NATIVE);
  if (has_def) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    hash_u8(ctx, 2);
    if (def->symbol != 0 && def->symbol < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      if (sym->module < program->modules.len) {
        hash_span(ctx, ms_names_span(program->names, program->modules.ptr[sym->module].id));
      } else {
        hash_u32(ctx, sym->module);
      }
      hash_span(ctx, ms_names_span(program->names, sym->name));
    } else {
      hash_span(ctx, ms_names_span(program->names, row->name));
    }
  } else {
    hash_u8(ctx, 1);
    hash_span(ctx, ms_names_span(program->names, row->name));
  }
  hash_u32(ctx, row->arg_count);
  const MsTy *args = ms_ty_args(types, ty);
  for (uint32_t i = 0; i < row->arg_count; i++) {
    hash_qual_type(program, args[i], ctx);
  }
  hash_u32(ctx, row->param_count);
  const MsTyParam *params = ms_ty_params(types, ty);
  for (uint32_t i = 0; i < row->param_count; i++) {
    hash_u8(ctx, params[i].flags);
    hash_qual_type(program, params[i].ty, ctx);
  }
  hash_qual_type(program, row->result, ctx);
}

uint64_t lower_vtable_type_id(const Lower *cx, MsTy iface, MsTy receiver) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-vt-id-v1"));
  hash_qual_type(cx->program, iface, &ctx);
  hash_qual_type(cx->program, receiver, &ctx);
  uint8_t hex[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, hex);
  const uint64_t id = hex16_to_u64(hex);
  return id != 0 ? id : 1;
}

MsName lower_ext_func_name(const Lower *cx, const LowerTarget *target) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-ext-fn-v1"));
  if (target->module < cx->program->modules.len) {
    hash_span(&ctx, ms_names_span(cx->program->names, cx->program->modules.ptr[target->module].id));
  } else {
    hash_u32(&ctx, target->module);
  }
  hash_qual_type(cx->program, target->receiver, &ctx);
  const MsSpan base = ms_names_span(cx->program->names, target->name);
  hash_span(&ctx, base);
  uint8_t hex[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, hex);
  MsStrBuild name = ms_strbuild_new();
  ms_strbuild_append(&name, base);
  ms_strbuild_append_byte(&name, '.');
  ms_strbuild_append(&name, ms_span_of(hex, 16));
  const MsName out = mir_name(cx->module, ms_strbuild_span(&name));
  ms_strbuild_free(&name);
  return out;
}

/* ---- per-file lowering ---- */

static MsSpan file_stem(MsSpan path) {
  MsSpan stem = path;
  for (size_t at = stem.len; at > 0; at--) {
    if (stem.ptr[at - 1] == '/' || stem.ptr[at - 1] == '\\') {
      stem = (MsSpan){stem.ptr + at, stem.len - at};
      break;
    }
  }
  if (stem.len > 3 && ms_span_is_text((MsSpan){stem.ptr + stem.len - 3, 3}, ".ms")) {
    stem.len -= 3;
  }
  return stem;
}

uint8_t *ms_lower_referenced_fns(MsCheckProgram *program, uint32_t entry_module) {
  uint8_t *ref = ms_alloc_zeroed(program->symbols.len + 1);
  if (entry_module < program->modules.len) {
    MsName main_name = MS_NAME_EMPTY;
    if (ms_names_find(program->names, ms_span_of_text("main"), &main_name)) {
      const MsSymbolId *found = ms_scope_get(&program->modules.ptr[entry_module].scope, main_name);
      if (found != NULL && *found < program->symbols.len) ref[*found] = 1;
    }
  }
  for (uint32_t m = 0; m < program->modules.len; m++) {
    const MsFacts *f = &program->modules.ptr[m].facts;
    for (uint32_t i = 0; i < f->node_count; i++) {
      const MsCall *c = ms_facts_call(f, i);
      if (c != NULL && c->callee.kind == MS_REF_FUNCTION) {
        const MsSymbolId sid = ms_check_decl_symbol(program, c->callee.decl.module, c->callee.decl.node);
        if (sid != 0 && sid < program->symbols.len) ref[sid] = 1;
      }
      const MsRef *r = ms_facts_ref(f, i);
      if (r != NULL && r->kind == MS_REF_FUNCTION) {
        const MsSymbolId sid = ms_check_decl_symbol(program, r->decl.module, r->decl.node);
        if (sid != 0 && sid < program->symbols.len) ref[sid] = 1;
      }
    }
  }
  return ref;
}

bool ms_lower_file(MsCheckProgram *program, uint32_t only_module, bool is_entry, const uint8_t *referenced_fns,
                   MirModule *module, MsStrBuild *error) {
  Lower cx;
  lower_init(&cx, program, module, error);
  cx.per_file = true;
  cx.only_module = only_module;

  const MsModuleInfo *info = &program->modules.ptr[only_module];
  module->name = mir_name(module, file_stem(ms_names_span(program->names, info->file)));

  MsSymbolId entry_sym = 0;
  uint32_t entry_func = MIR_NONE;
  bool ok = true;
  if (is_entry) {
    MsName main_name = MS_NAME_EMPTY;
    const MsSymbolId *found = NULL;
    if (ms_names_find(program->names, ms_span_of_text("main"), &main_name)) {
      found = ms_scope_get(&info->scope, main_name);
    }
    ok = found != NULL || lower_user_fail(&cx, "the entry file has no `main` function; declare `fn main()`");
    if (ok) {
      entry_sym = *found;
      LowerTarget target = lower_symbol_target(&cx, entry_sym);
      entry_func = lower_instance(&cx, &target, NULL, 0, NULL);
      ok = entry_func != MIR_NONE;
    }
  }

  /* Seed every referenced non-generic user function declared in `only_module`. */
  for (uint32_t sid = info->symbols_from; ok && sid < info->symbols_to && sid < program->symbols.len; sid++) {
    if (sid == entry_sym) continue;
    if (referenced_fns != NULL && !referenced_fns[sid]) continue;
    const MsSymbol *sym = &program->symbols.ptr[sid];
    if (sym->kind != MS_SYMBOL_FN || sym->native != MS_NATIVE_SOURCE || sym->var_count != 0) continue;
    const LowerTarget target = lower_symbol_target(&cx, sid);
    if (target.func == NULL || target.func->external || target.func->bodiless || target.func->deferred ||
        target.func->body.len == 0 || target.func->type_params.len != 0) {
      continue;
    }
    ok = lower_instance(&cx, &target, NULL, 0, NULL) != MIR_NONE;
  }

  /* Seed every non-generic method implemented in `only_module`. */
  for (size_t i = 0; ok && i < program->methods.len; i++) {
    const MsMethodEntry *entry = &program->methods.ptr[i];
    if (entry->module != only_module || entry->variables.len != 0 || entry->source == NULL) continue;
    const MsFunc *func = &entry->source->func;
    if (func->external || func->bodiless || func->deferred || func->body.len == 0 || func->type_params.len != 0) {
      continue;
    }
    LowerTarget target = {entry->module, entry->source->id, func, func->name, entry->ty,
                          {NULL, 0}, NULL, 0, entry->receiver,
                          (uint8_t)((entry->source->mutating ? MS_PARAM_VAR : 0) |
                                    (entry->source->consuming ? MS_PARAM_MOVE : 0)),
                          false};
    ok = lower_instance(&cx, &target, NULL, 0, NULL) != MIR_NONE;
  }

  ok = ok && lower_pending(&cx);
  if (ok && is_entry) {
    const uint32_t start = lower_entry_status(&cx, entry_func);
    ok = start != MIR_NONE;
    module->entry = start;
    if (start != MIR_NONE) {
      module->funcs.ptr[start].linkage = ML_EXPORT;
    }
  }
  lower_release(&cx);
  return ok && !cx.failed;
}

/* ---- cross-module generic-body & ret_borrowed dependency hashes ---- */

static void hash_decl_slice(MsSha256 *ctx, MsSpan source, uint32_t start, uint32_t end) {
  if (start <= end && end <= source.len) {
    hash_span(ctx, ms_span_of(source.ptr + start, end - start));
  }
}

typedef struct BorrowSummaryWalk {
  const MsFacts *facts;
  MsSpan source;
  MsSha256 *ctx;
  bool has_resource_closer;
} BorrowSummaryWalk;

static void walk_borrow_summary_stmt(void *env, const MsStmt *stmt) {
  BorrowSummaryWalk *w = env;
  if (stmt->kind == MS_S_BIND) {
    const MsCloser *closer = ms_facts_closer(w->facts, stmt->u.bind.pattern->id);
    if (closer != NULL && (closer->flags & MS_CLOSER_DROP) == 0) {
      w->has_resource_closer = true;
    }
  } else if (stmt->kind == MS_S_RETURN) {
    hash_u8(w->ctx, 1);
    if (stmt->u.expr != NULL && stmt->pos.offset <= stmt->u.expr->end.offset &&
        stmt->u.expr->end.offset <= w->source.len) {
      hash_decl_slice(w->ctx, w->source, stmt->pos.offset, stmt->u.expr->end.offset);
    } else {
      hash_u8(w->ctx, 0);
    }
  }
}

/* For non-generic `result_borrows` callables, callers only read `borrows_result()` (which inspects non-drop
 * closer bindings and `return` expressions), never the rest of the body. */
static void hash_borrow_body_summary(MsSha256 *ctx, const MsModuleInfo *info, const MsFunc *func) {
  BorrowSummaryWalk walk = {.facts = &info->facts, .source = info->source, .ctx = ctx, .has_resource_closer = false};
  const MsVisitor visitor = {.ctx = &walk, .stmt = walk_borrow_summary_stmt};
  ms_walk_block(&visitor, func->body);
  hash_u8(ctx, walk.has_resource_closer ? 2 : 3);
}

static void compute_self_dep_hash(const MsCheckProgram *program, uint32_t module, uint8_t out[MS_SHA256_HEX_LEN]) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  const MsModule *tree = info->tree;
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-file-self-dep-v2"));
  for (uint32_t i = 0; tree != NULL && i < tree->ndecls; i++) {
    const MsDecl *d = tree->decls[i];
    const uint32_t decl_end = i + 1 < tree->ndecls ? tree->decls[i + 1]->pos.offset : (uint32_t)info->source.len;
    if (d->kind == MS_D_FN) {
      const MsFunc *f = &d->u.fn;
      if (f->type_params.len > 0) {
        hash_u8(&ctx, 1);
        hash_span(&ctx, ms_names_span(program->names, f->name));
        hash_decl_slice(&ctx, info->source, d->pos.offset, decl_end);
      } else if (ms_own_result_is_borrowed(program, module, d->id)) {
        hash_u8(&ctx, 2);
        hash_span(&ctx, ms_names_span(program->names, f->name));
        hash_borrow_body_summary(&ctx, info, f);
      }
    } else if (d->kind == MS_D_IMPL) {
      const bool impl_gen = d->u.impl.bounds.len > 0 ||
                            (d->u.impl.receiver != NULL && d->u.impl.receiver->args.len > 0);
      if (impl_gen) {
        hash_u8(&ctx, 3);
        hash_decl_slice(&ctx, info->source, d->pos.offset, decl_end);
      } else {
        for (uint32_t k = 0; k < d->u.impl.methods.len; k++) {
          const MsMethod *meth = d->u.impl.methods.ptr[k];
          if (meth->func.type_params.len > 0) {
            const uint32_t meth_end =
                k + 1 < d->u.impl.methods.len ? d->u.impl.methods.ptr[k + 1]->pos.offset : decl_end;
            hash_u8(&ctx, 4);
            hash_u32(&ctx, k);
            hash_span(&ctx, ms_names_span(program->names, meth->func.name));
            hash_decl_slice(&ctx, info->source, meth->pos.offset, meth_end);
          } else if (ms_own_result_is_borrowed(program, module, meth->id)) {
            hash_u8(&ctx, 5);
            hash_u32(&ctx, k);
            hash_span(&ctx, ms_names_span(program->names, meth->func.name));
            hash_borrow_body_summary(&ctx, info, &meth->func);
          }
        }
      }
    }
  }
  ms_sha256_finish_hex(&ctx, out);
}

typedef struct DepIdRef {
  uint32_t module;
  MsSpan id;
} DepIdRef;

static int64_t cmp_dep_id_ref(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  DepIdRef l, r;
  __builtin_memcpy(&l, a, sizeof l);
  __builtin_memcpy(&r, b, sizeof r);
  return ms_span_compare(l.id, r.id);
}

void ms_lower_file_dep_hashes(MsCheckProgram *program, const uint8_t *referenced_fns, uint8_t (*out_hashes)[32]) {
  const uint32_t n = program->user_modules < program->modules.len
                         ? program->user_modules
                         : (uint32_t)program->modules.len;
  if (n == 0) return;

  uint8_t (*self_hash)[MS_SHA256_HEX_LEN] = ms_alloc_zeroed(n * sizeof *self_hash);
  for (uint32_t m = 0; m < n; m++) {
    compute_self_dep_hash(program, m, self_hash[m]);
  }

  /* Build combined direct dep adjacency (imports + resolved cross-module calls/refs). */
  uint32_t *offsets = ms_alloc((n + 1) * sizeof *offsets);
  uint32_t *targets = NULL;
  size_t tlen = 0, tcap = 0;
  uint32_t *mark = ms_alloc_zeroed(n * sizeof *mark);
  for (uint32_t m = 0; m < n; m++) {
    const uint32_t gen = m + 1;
    mark[m] = gen;
    offsets[m] = (uint32_t)tlen;
    const MsModuleInfo *ci = &program->modules.ptr[m];
    for (uint32_t j = 0; ci->targets != NULL && j < ci->tree->nimports; j++) {
      const int32_t t = ci->targets[j];
      if (t >= 0 && (uint32_t)t < n && mark[t] != gen) {
        mark[t] = gen;
        if (tlen == tcap) {
          tcap = tcap == 0 ? 64 : tcap * 2;
          targets = ms_realloc(targets, tcap * sizeof *targets);
        }
        targets[tlen++] = (uint32_t)t;
      }
    }
    const MsFacts *f = &ci->facts;
    for (uint32_t i = 0; i < f->node_count; i++) {
      const MsCall *c = ms_facts_call(f, i);
      if (c != NULL && (c->callee.kind == MS_REF_FUNCTION || c->callee.kind == MS_REF_METHOD)) {
        const uint32_t t = c->callee.decl.module;
        if (t < n && mark[t] != gen) {
          mark[t] = gen;
          if (tlen == tcap) {
            tcap = tcap == 0 ? 64 : tcap * 2;
            targets = ms_realloc(targets, tcap * sizeof *targets);
          }
          targets[tlen++] = t;
        }
      }
      const MsRef *r = ms_facts_ref(f, i);
      if (r != NULL && (r->kind == MS_REF_FUNCTION || r->kind == MS_REF_METHOD)) {
        const uint32_t t = r->decl.module;
        if (t < n && mark[t] != gen) {
          mark[t] = gen;
          if (tlen == tcap) {
            tcap = tcap == 0 ? 64 : tcap * 2;
            targets = ms_realloc(targets, tcap * sizeof *targets);
          }
          targets[tlen++] = t;
        }
      }
    }
  }
  offsets[n] = (uint32_t)tlen;
  ms_free(mark);

  uint8_t *seen = ms_alloc_zeroed(n);
  uint32_t *stack = ms_alloc(n * sizeof *stack);
  DepIdRef *by_id = ms_alloc(n * sizeof *by_id);
  for (uint32_t m = 0; m < n; m++) {
    __builtin_memset(seen, 0, n);
    size_t top = 0, nclosure = 0;
    stack[top++] = m;
    seen[m] = 1;
    while (top > 0) {
      const uint32_t cur = stack[--top];
      for (uint32_t j = offsets[cur]; j < offsets[cur + 1]; j++) {
        const uint32_t t = targets[j];
        if (t >= n || seen[t]) continue;
        seen[t] = 1;
        by_id[nclosure++] = (DepIdRef){.module = t, .id = ms_names_span(program->names, program->modules.ptr[t].id)};
        stack[top++] = t;
      }
    }
    if (nclosure > 1) ms_sort((uint8_t *)by_id, nclosure, sizeof *by_id, cmp_dep_id_ref, NULL);
    MsSha256 ctx;
    ms_sha256_init(&ctx);
    ms_sha256_update(&ctx, ms_span_of_text("ms-file-deps-v2"));
    hash_u32(&ctx, (uint32_t)nclosure);
    for (size_t i = 0; i < nclosure; i++) {
      hash_span(&ctx, by_id[i].id);
      ms_sha256_update(&ctx, ms_span_of(self_hash[by_id[i].module], MS_SHA256_HEX_LEN));
    }
    if (referenced_fns != NULL) {
      const MsModuleInfo *mi = &program->modules.ptr[m];
      for (uint32_t sid = mi->symbols_from; sid < mi->symbols_to && sid < program->symbols.len; sid++) {
        if (referenced_fns[sid]) {
          hash_span(&ctx, ms_names_span(program->names, program->symbols.ptr[sid].name));
        }
      }
    }
    uint8_t full[MS_SHA256_HEX_LEN];
    ms_sha256_finish_hex(&ctx, full);
    __builtin_memcpy(out_hashes[m], full, 32);
  }
  ms_free(by_id);
  ms_free(stack);
  ms_free(seen);
  ms_free(targets);
  ms_free(offsets);
  ms_free(self_hash);
}
