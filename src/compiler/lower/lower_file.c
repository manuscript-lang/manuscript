/* compiler/lower/lower_file.c: lowering one module as a unit, deterministic module-qualified hashes, dependency hashes, and test/bench entries. */
#include "compiler/lower/lower_internal.h"

#include "base/alloc.h"
#include "base/sha256.h"
#include "base/sort.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"

static uint64_t hex16_to_u64(const uint8_t hex[16]) {
  uint64_t acc = 0;
  for (unsigned i = 0; i < 16; i++) acc = (acc << 4) | (uint64_t)(hex[i] >= '0' && hex[i] <= '9' ? hex[i] - '0' : hex[i] - 'a' + 10);
  return acc;
}

static void hash_module_id(const MsCheckProgram *program, uint32_t module, MsSha256 *ctx) {
  if (module < program->modules.len) ms_sha256_span(ctx, ms_names_span(program->names, program->modules.ptr[module].id));
  else ms_sha256_u32(ctx, module);
}

static void hash_qual_type(const MsCheckProgram *program, MsTy ty, MsSha256 *ctx) {
  if (ty == MS_TY_NONE) { ms_sha256_u8(ctx, 0); return; }
  const MsTyTable *types = &program->types;
  const MsTyRow *row = ms_ty_row(types, ty);
  ms_sha256_u8(ctx, 1);
  ms_sha256_u8(ctx, row->kind);
  ms_sha256_u8(ctx, row->builtin);
  ms_sha256_u8(ctx, row->result_ref ? 1 : 0);
  const bool has_def = row->def != 0 && (row->kind == MS_TY_TYPE || row->kind == MS_TY_ALTERNATIVE ||
                                        row->kind == MS_TY_CONTRACT || row->kind == MS_TY_NATIVE);
  if (has_def) {
    const MsDef *def = ms_defs_get(&program->defs, row->def);
    ms_sha256_u8(ctx, 2);
    if (def->symbol != 0 && def->symbol < program->symbols.len) {
      const MsSymbol *sym = &program->symbols.ptr[def->symbol];
      hash_module_id(program, sym->module, ctx);
      ms_sha256_span(ctx, ms_names_span(program->names, sym->name));
    } else {
      ms_sha256_span(ctx, ms_names_span(program->names, row->name));
    }
  } else {
    ms_sha256_u8(ctx, 1);
    ms_sha256_span(ctx, ms_names_span(program->names, row->name));
  }
  ms_sha256_u32(ctx, row->arg_count);
  const MsTy *args = ms_ty_args(types, ty);
  for (uint32_t i = 0; i < row->arg_count; i++) hash_qual_type(program, args[i], ctx);
  ms_sha256_u32(ctx, row->param_count);
  const MsTyParam *params = ms_ty_params(types, ty);
  for (uint32_t i = 0; i < row->param_count; i++) {
    ms_sha256_u8(ctx, params[i].flags);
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

/* The linker name of a unit function: its own name and a hash of its module, receiver and name, so it is the same
 * in every unit and every build, whatever else the module holds. */
static void ext_func_name(const MsCheckProgram *program, uint32_t module, MsTy receiver, MsName name, MsStrBuild *out) {
  MsSha256 ctx;
  ms_sha256_init(&ctx);
  ms_sha256_update(&ctx, ms_span_of_text("ms-ext-fn-v1"));
  hash_module_id(program, module, &ctx);
  hash_qual_type(program, receiver, &ctx);
  const MsSpan base = ms_names_span(program->names, name);
  ms_sha256_span(&ctx, base);
  uint8_t hex[MS_SHA256_HEX_LEN];
  ms_sha256_finish_hex(&ctx, hex);
  ms_strbuild_append(out, base);
  ms_strbuild_append_byte(out, '.');
  ms_strbuild_append(out, ms_span_of(hex, 16));
}

MsName lower_ext_func_name(const Lower *cx, const LowerTarget *target) {
  MsStrBuild name = ms_strbuild_new();
  ext_func_name(cx->program, target->module, target->receiver, target->name, &name);
  const MsName out = mir_name(cx->module, ms_strbuild_span(&name));
  ms_strbuild_free(&name);
  return out;
}

/* ---- lowering one module as a unit ---- */

static MsSpan file_stem(MsSpan path) {
  MsSpan stem = path;
  for (size_t at = stem.len; at > 0; at--) {
    if (stem.ptr[at - 1] == '/' || stem.ptr[at - 1] == '\\') { stem = (MsSpan){stem.ptr + at, stem.len - at}; break; }
  }
  if (stem.len > 3 && ms_span_is_text((MsSpan){stem.ptr + stem.len - 3, 3}, ".ms")) stem.len -= 3;
  return stem;
}

/* A function its module's unit can define: source that takes no type argument and that the checker has checked. */
static bool is_seedable_func(const MsFunc *f) {
  return f != NULL && !f->external && !f->bodiless && !f->deferred && f->type_params.len == 0;
}

static bool unit_function(const MsCheckProgram *program, uint32_t module, MsSymbolId sid) {
  const MsSymbol *sym = &program->symbols.ptr[sid];
  return sym->module == module && sym->kind == MS_SYMBOL_FN && sym->native == MS_NATIVE_SOURCE && sym->var_count == 0 &&
         sym->decl != NULL && sym->decl->kind == MS_D_FN && is_seedable_func(&sym->decl->u.fn);
}

static bool unit_method(const MsMethodEntry *e, uint32_t module) {
  return e->module == module && e->variables.len == 0 && e->source != NULL && is_seedable_func(&e->source->func);
}

static int64_t compare_exports(uint8_t *env, const uint8_t *left, const uint8_t *right) {
  (void)env;
  MsLowerExport a, b;
  __builtin_memcpy(&a, left, sizeof a);
  __builtin_memcpy(&b, right, sizeof b);
  return ms_span_compare(a.name, b.name);
}

void ms_lower_unit_exports(MsCheckProgram *program, uint32_t module, MsArena *arena, MsLowerExportList *out) {
  const MsModuleInfo *info = &program->modules.ptr[module];
  MsStrBuild name = ms_strbuild_new();
  for (uint32_t sid = info->symbols_from; sid < info->symbols_to && sid < program->symbols.len; sid++) {
    if (!unit_function(program, module, sid)) continue;
    ms_strbuild_clear(&name);
    ext_func_name(program, module, MS_TY_NONE, program->symbols.ptr[sid].name, &name);
    ms_lower_export_list_push(out, (MsLowerExport){ms_arena_copy(arena, ms_strbuild_span(&name)), program->symbols.ptr[sid].decl->id});
  }
  for (size_t i = 0; i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    if (!unit_method(e, module)) continue;
    const LowerTarget target = lower_method_target(e);
    ms_strbuild_clear(&name);
    ext_func_name(program, module, target.receiver, target.name, &name);
    ms_lower_export_list_push(out, (MsLowerExport){ms_arena_copy(arena, ms_strbuild_span(&name)), target.node});
  }
  ms_strbuild_free(&name);
  if (out->len > 1) ms_sort((uint8_t *)out->ptr, out->len, sizeof *out->ptr, compare_exports, NULL);
}

static MsSymbolId find_scope_symbol(const MsCheckProgram *program, uint32_t module, const char *name) {
  MsName id = MS_NAME_EMPTY;
  if (!ms_names_find(program->names, ms_span_of_text(name), &id)) return 0;
  const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].scope, id);
  return found != NULL ? *found : 0;
}

static bool is_wanted(const uint32_t *wanted, size_t nwanted, uint32_t node) {
  size_t low = 0, high = nwanted;
  while (low < high) {
    const size_t mid = low + (high - low) / 2;
    if (wanted[mid] < node) low = mid + 1;
    else high = mid;
  }
  return low < nwanted && wanted[low] == node;
}

bool ms_lower_unit(MsCheckProgram *program, uint32_t only_module, bool is_entry, const uint32_t *wanted, size_t nwanted,
                   MirModule *module, MsLowerNeedList *needs, MsStrBuild *error) {
  Lower cx;
  lower_init(&cx, program, module, error);
  cx.per_file = true;
  cx.only_module = only_module;
  cx.needs = needs;
  const MsModuleInfo *info = &program->modules.ptr[only_module];
  module->name = mir_name(module, file_stem(ms_names_span(program->names, info->file)));
  MsSymbolId entry_sym = 0;
  uint32_t entry_func = MIR_NONE;
  bool ok = true;
  if (is_entry) {
    entry_sym = find_scope_symbol(program, only_module, "main");
    ok = entry_sym != 0 || lower_user_fail(&cx, "the entry file has no `main` function; declare `fn main()`");
    if (ok) {
      const LowerTarget target = lower_symbol_target(&cx, entry_sym);
      entry_func = lower_instance(&cx, &target, NULL, 0, NULL);
      ok = entry_func != MIR_NONE;
    }
  }
  for (uint32_t sid = info->symbols_from; ok && sid < info->symbols_to && sid < program->symbols.len; sid++) {
    if (sid == entry_sym || !unit_function(program, only_module, sid) ||
        !is_wanted(wanted, nwanted, program->symbols.ptr[sid].decl->id)) continue;
    const LowerTarget target = lower_symbol_target(&cx, sid);
    ok = lower_instance(&cx, &target, NULL, 0, NULL) != MIR_NONE;
  }
  for (size_t i = 0; ok && i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    if (!unit_method(e, only_module) || !is_wanted(wanted, nwanted, e->source->id)) continue;
    const LowerTarget target = lower_method_target(e);
    ok = lower_instance(&cx, &target, NULL, 0, NULL) != MIR_NONE;
  }
  ok = ok && lower_pending(&cx);
  if (ok && is_entry) {
    const uint32_t start = lower_entry_status(&cx, entry_func);
    ok = start != MIR_NONE;
    module->entry = start;
    if (start != MIR_NONE) module->funcs.ptr[start].linkage = ML_EXPORT;
  }
  lower_release(&cx);
  return ok && !cx.failed;
}

/* ---- cross-module generic-body & ret_borrowed dependency hashes ---- */

static void hash_decl_slice(MsSha256 *ctx, MsSpan source, uint32_t start, uint32_t end) {
  if (start <= end && end <= source.len) ms_sha256_span(ctx, ms_span_of(source.ptr + start, end - start));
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
    if (closer != NULL && (closer->flags & MS_CLOSER_DROP) == 0) w->has_resource_closer = true;
  } else if (stmt->kind == MS_S_RETURN) {
    ms_sha256_u8(w->ctx, 1);
    if (stmt->u.expr != NULL && stmt->pos.offset <= stmt->u.expr->end.offset && stmt->u.expr->end.offset <= w->source.len) {
      hash_decl_slice(w->ctx, w->source, stmt->pos.offset, stmt->u.expr->end.offset);
    } else {
      ms_sha256_u8(w->ctx, 0);
    }
  }
}

static void hash_borrow_body_summary(MsSha256 *ctx, const MsModuleInfo *info, const MsFunc *func) {
  BorrowSummaryWalk walk = {.facts = &info->facts, .source = info->source, .ctx = ctx};
  const MsVisitor visitor = {.ctx = &walk, .stmt = walk_borrow_summary_stmt};
  ms_walk_block(&visitor, func->body);
  ms_sha256_u8(ctx, walk.has_resource_closer ? 2 : 3);
}

static void hash_callable_dep(MsSha256 *ctx, const MsCheckProgram *program, uint32_t module, const MsModuleInfo *info,
                              const MsFunc *f, MsNode id, uint32_t start, uint32_t end, bool is_method, uint32_t meth_idx) {
  const bool generic = f->type_params.len > 0;
  if (!generic && !ms_own_result_is_borrowed(program, module, id)) return;
  ms_sha256_u8(ctx, (uint8_t)((generic ? 1 : 2) + (is_method ? 3 : 0)));
  if (is_method) ms_sha256_u32(ctx, meth_idx);
  ms_sha256_span(ctx, ms_names_span(program->names, f->name));
  if (generic) hash_decl_slice(ctx, info->source, start, end);
  else hash_borrow_body_summary(ctx, info, f);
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
      hash_callable_dep(&ctx, program, module, info, &d->u.fn, d->id, d->pos.offset, decl_end, false, 0);
    } else if (d->kind == MS_D_IMPL) {
      if (d->u.impl.bounds.len > 0 || (d->u.impl.receiver != NULL && d->u.impl.receiver->args.len > 0)) {
        ms_sha256_u8(&ctx, 3);
        hash_decl_slice(&ctx, info->source, d->pos.offset, decl_end);
      } else {
        for (uint32_t k = 0; k < d->u.impl.methods.len; k++) {
          const MsMethod *m = d->u.impl.methods.ptr[k];
          const uint32_t meth_end = k + 1 < d->u.impl.methods.len ? d->u.impl.methods.ptr[k + 1]->pos.offset : decl_end;
          hash_callable_dep(&ctx, program, module, info, &m->func, m->id, m->pos.offset, meth_end, true, k);
        }
      }
    }
  }
  ms_sha256_finish_hex(&ctx, out);
}

typedef struct DepIdRef { uint32_t module; MsSpan id; } DepIdRef;

static int64_t cmp_dep_id_ref(uint8_t *env, const uint8_t *a, const uint8_t *b) {
  (void)env;
  DepIdRef l, r;
  __builtin_memcpy(&l, a, sizeof l);
  __builtin_memcpy(&r, b, sizeof r);
  return ms_span_compare(l.id, r.id);
}

static void add_dep_edge(MirIdList *targets, uint32_t *mark, uint32_t gen, uint32_t n, uint32_t t) {
  if (t < n && mark[t] != gen) { mark[t] = gen; mir_idlist_push(targets, t); }
}

void ms_lower_unit_dep_hashes(MsCheckProgram *program, uint8_t (*out_hashes)[32]) {
  const uint32_t n = program->user_modules < program->modules.len ? program->user_modules : (uint32_t)program->modules.len;
  if (n == 0) return;
  uint8_t (*self_hash)[MS_SHA256_HEX_LEN] = ms_alloc_zeroed(n * sizeof *self_hash);
  for (uint32_t m = 0; m < n; m++) compute_self_dep_hash(program, m, self_hash[m]);
  uint32_t *offsets = ms_alloc((n + 1) * sizeof *offsets), *mark = ms_alloc_zeroed(n * sizeof *mark);
  MirIdList targets = {0};
  for (uint32_t m = 0; m < n; m++) {
    const uint32_t gen = m + 1;
    mark[m] = gen;
    offsets[m] = (uint32_t)targets.len;
    const MsModuleInfo *ci = &program->modules.ptr[m];
    for (uint32_t j = 0; ci->targets != NULL && j < ci->tree->nimports; j++) {
      if (ci->targets[j] >= 0) add_dep_edge(&targets, mark, gen, n, (uint32_t)ci->targets[j]);
    }
    const MsFacts *f = &ci->facts;
    for (uint32_t i = 0; i < f->node_count; i++) {
      const MsCall *c = ms_facts_call(f, i);
      const MsRef *refs[2] = {c != NULL ? &c->callee : NULL, ms_facts_ref(f, i)};
      for (int k = 0; k < 2; k++) {
        if (refs[k] != NULL && (refs[k]->kind == MS_REF_FUNCTION || refs[k]->kind == MS_REF_METHOD)) {
          add_dep_edge(&targets, mark, gen, n, refs[k]->decl.module);
        }
      }
    }
  }
  offsets[n] = (uint32_t)targets.len;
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
        const uint32_t t = targets.ptr[j];
        if (t < n && !seen[t]) {
          seen[t] = 1;
          by_id[nclosure++] = (DepIdRef){t, ms_names_span(program->names, program->modules.ptr[t].id)};
          stack[top++] = t;
        }
      }
    }
    if (nclosure > 1) ms_sort((uint8_t *)by_id, nclosure, sizeof *by_id, cmp_dep_id_ref, NULL);
    MsSha256 ctx;
    ms_sha256_init(&ctx);
    ms_sha256_update(&ctx, ms_span_of_text("ms-file-deps-v2"));
    ms_sha256_u32(&ctx, (uint32_t)nclosure);
    for (size_t i = 0; i < nclosure; i++) {
      ms_sha256_span(&ctx, by_id[i].id);
      ms_sha256_update(&ctx, ms_span_of(self_hash[by_id[i].module], MS_SHA256_HEX_LEN));
    }
    uint8_t full[MS_SHA256_HEX_LEN];
    ms_sha256_finish_hex(&ctx, full);
    __builtin_memcpy(out_hashes[m], full, 32);
  }
  ms_free(by_id);
  ms_free(stack);
  ms_free(seen);
  mir_idlist_free(&targets);
  ms_free(offsets);
  ms_free(self_hash);
}

/* ---- test & bench entries (`ms_lower_tests`, `ms_lower_benches`) ---- */

typedef struct TestRun {
  Lower *cx;
  uint32_t plain, run_files, driver;
  MirTy test_fn, runner_fn;
  uint32_t next_index;
  bool bench;
  MsSymbolId fixture_driver;
} TestRun;

static MsSymbolId module_symbol(const MsCheckProgram *program, const char *module, const char *name) {
  for (uint32_t i = program->user_modules; i < program->modules.len; i++) {
    if (ms_span_ends_with_text(ms_names_span(program->names, program->modules.ptr[i].file), module)) {
      return find_scope_symbol(program, i, name);
    }
  }
  return 0;
}

static uint32_t lower_sym_inst(Lower *cx, MsSymbolId sym, const MsTy *args, uint32_t nargs) {
  const LowerTarget target = lower_symbol_target(cx, sym);
  return lower_instance(cx, &target, args, nargs, NULL);
}

static LowerFn test_closure_begin(Lower *cx, uint32_t mod, MirTy fn_ty, uint32_t nvars, bool init, uint32_t *slot_out,
                                  MirValue *params, uint32_t nparams) {
  *slot_out = lower_closure_func(cx, fn_ty, NULL, 0);
  const MirFunc reserved = cx->module->funcs.ptr[*slot_out];
  LowerFn fn = lower_fn_begin(cx, mod, &reserved, MFK_CLOSURE, nvars, init);
  mir_b_params(&fn.b, params, nparams);
  return fn;
}

static uint32_t test_fn_finish(LowerFn *fn, uint32_t slot, bool ok, MirFuncKind kind, MirLinkage linkage, MirValue ret,
                               bool unwind, const char *err) {
  if (unwind) {
    fn_scope_unwind(fn, 0);
    mir_b_ret(&fn->b, ret);
  }
  return lower_fn_finish(fn, slot, ok, kind, linkage, err) ? slot : MIR_NONE;
}

static MirValue closures_list(LowerFn *fn, const uint32_t *funcs, uint32_t count, MirTy elem_ty, MirTy list_ty) {
  if (count == 0) {
    const MirValue fresh = mir_b_list_new(&fn->b, mir_ty_data(fn->cx->module, list_ty)->elem, mir_b_iconst(&fn->b, 0));
    fn_own_result(fn, fresh);
    return fresh;
  }
  MirValue *items = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count);
  for (uint32_t i = 0; i < count; i++) items[i] = fn_emit0(fn, MOP_ClosureNew, mir_imm_func(funcs[i]), elem_ty);
  if (mir_needs_drop(fn->cx->module, mir_ty_data(fn->cx->module, list_ty)->elem)) {
    for (uint32_t i = 0; i < count; i++) mir_b_disown(&fn->b, items[i]);
  }
  return fn_emit(fn, MOP_ListLit, items, count, mir_imm_none(), list_ty);
}

static uint32_t lower_test(TestRun *run, uint32_t module_index, const MsDecl *decl, MirTy test_fn, MsTy fixture) {
  Lower *cx = run->cx;
  const uint32_t *lc = cx->program->modules.ptr[module_index].facts.local_counts;
  uint32_t slot = MIR_NONE;
  MirValue values[2];
  LowerFn fn = test_closure_begin(cx, module_index, test_fn, lc != NULL ? lc[decl->id] : 0, true, &slot, values, fixture == MS_TY_NONE ? 1 : 2);
  fn.param_vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, 2);
  if (fixture != MS_TY_NONE) fn_bind_var_param(&fn, &fn.param_vars[0], values[1], fn_type(&fn, fixture));
  fn_find_shared(&fn, decl->u.test.body);
  if (decl->u.test.bench && decl->u.test.body.len > 0) fn.sink_stmt = decl->u.test.body.ptr[decl->u.test.body.len - 1];
  const bool ok = fn_stmts(&fn, decl->u.test.body);
  const MirValue done = !fn.terminated ? fn_result_wrap(&fn, MIR_NONE) : MIR_NONE;
  if (test_fn_finish(&fn, slot, ok, MFK_CLOSURE, ML_INTERNAL, done, !fn.terminated, "a test function could not be built") == MIR_NONE) return MIR_NONE;
  cx->module->funcs.ptr[slot].runs_once = !decl->u.test.bench;
  cx->module->funcs.ptr[slot].display = lower_fmt_name(cx, decl->u.test.bench ? "bench %.*s" : "test %.*s",
                                                       (int)decl->u.test.name.len, (const char *)decl->u.test.name.ptr);
  return slot;
}

static uint32_t bench_closure(TestRun *run, uint32_t mod, uint32_t body, MirTy test_fn, MsTy fixture, int64_t per) {
  Lower *cx = run->cx;
  const uint32_t driver = fixture != MS_TY_NONE ? lower_sym_inst(cx, run->fixture_driver, &fixture, 1) : run->driver;
  if (driver == MIR_NONE) return MIR_NONE;
  uint32_t slot = MIR_NONE;
  MirValue values[2];
  LowerFn fn = test_closure_begin(cx, mod, test_fn, 0, false, &slot, values, fixture != MS_TY_NONE ? 2 : 1);
  const MirValue closure = fn_emit0(&fn, MOP_ClosureNew, mir_imm_func(body), test_fn);
  if (cx->module->funcs.ptr[driver].params[0].mode == MM_MOVE) mir_b_disown(&fn.b, closure);
  const MirValue args[3] = {closure, mir_b_iconst(&fn.b, per), fixture != MS_TY_NONE ? values[1] : MIR_NONE};
  const MirValue result = mir_b_call(&fn.b, driver, args, fixture != MS_TY_NONE ? 3 : 2);
  fn_own_result(&fn, result);
  mir_b_disown(&fn.b, result);
  return test_fn_finish(&fn, slot, true, MFK_CLOSURE, ML_INTERNAL, result, true, "a test function could not be built");
}

static uint32_t *lower_test_list(TestRun *run, uint32_t mod, const MsDecl **decls, uint32_t count, MirTy test_fn, MsTy fixture) {
  uint32_t *tests = MS_ARENA_NEW_ARRAY(&run->cx->module->arena, uint32_t, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) {
    tests[i] = lower_test(run, mod, decls[i], test_fn, fixture);
    if (tests[i] != MIR_NONE && run->bench) tests[i] = bench_closure(run, mod, tests[i], test_fn, fixture, decls[i]->u.test.per);
    if (tests[i] == MIR_NONE) return NULL;
  }
  return tests;
}

static uint32_t lower_runner_call(TestRun *run, uint32_t mod, uint32_t driver, uint32_t file, const uint32_t *tests,
                                  uint32_t count, uint32_t first_index, MirTy test_fn, MirTy closures_ty, MirTy indices_ty,
                                  MirValue *prefix, uint32_t nprefix) {
  Lower *cx = run->cx;
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[10];
  LowerFn fn = test_closure_begin(cx, mod, run->runner_fn, 0, false, &slot, params, 3);
  args[0] = mir_b_iconst(&fn.b, file);
  for (uint32_t i = 0; i < nprefix; i++) args[1 + i] = prefix[i];
  args[1 + nprefix] = closures_list(&fn, tests, count, test_fn, closures_ty);
  MirValue *idx = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) idx[i] = mir_b_iconst(&fn.b, (int64_t)first_index + i);
  args[2 + nprefix] = count == 0 ? mir_b_list_new(&fn.b, MIR_INT, mir_b_iconst(&fn.b, 0))
                                 : fn_emit(&fn, MOP_ListLit, idx, count, mir_imm_none(), indices_ty);
  if (count == 0) fn_own_result(&fn, args[2 + nprefix]);
  args[3 + nprefix] = params[1];
  args[4 + nprefix] = params[2];
  fn_own_result(&fn, mir_b_call(&fn.b, driver, args, 5 + nprefix));
  return test_fn_finish(&fn, slot, true, MFK_CLOSURE, ML_INTERNAL, MIR_NONE, true, "a test function could not be built");
}

static uint32_t lower_fixture_runner(TestRun *run, uint32_t mod, uint32_t file, MsSymbolId factory,
                                     const MsDecl **decls, uint32_t count, uint32_t first_index) {
  static const MsHook HOOKS[4] = {MS_HOOK_BEFORE_ALL, MS_HOOK_BEFORE_EACH, MS_HOOK_AFTER_EACH, MS_HOOK_AFTER_ALL};
  Lower *cx = run->cx;
  const MsTy fixture = ms_ty_result(&cx->program->types, cx->program->symbols.ptr[factory].ty);
  const uint32_t f_run = lower_sym_inst(cx, module_symbol(cx->program, "internal/test/runner.ms", "run_fixture_file"), &fixture, 1);
  if (f_run == MIR_NONE) return MIR_NONE;
  const MirParam *rp = cx->module->funcs.ptr[f_run].params;
  const MirTyData *record = mir_ty_data(cx->module, rp[0].ty);
  /* Fixture[F] fields: make, before_all, before_each, after_each, after_all, tests. Lowering the tests and hooks adds
   * types, which moves `type_defs`, so the field types are copied out first. */
  MirTy field_ty[6];
  for (uint32_t i = 0; i < 6; i++) field_ty[i] = cx->module->type_defs.ptr[record->id].fields[i].ty;
  const MirTy test_fn = mir_ty_data(cx->module, field_ty[5])->elem;
  const uint32_t *tests = lower_test_list(run, mod, decls, count, test_fn, fixture);
  const uint32_t make_fn = tests != NULL ? lower_sym_inst(cx, factory, NULL, 0) : MIR_NONE;
  const uint32_t make = make_fn != MIR_NONE ? lower_forwarding_closure(cx, field_ty[0], make_fn) : MIR_NONE;
  if (make == MIR_NONE) return MIR_NONE;
  uint32_t hooks[5];
  hooks[0] = make;
  for (uint32_t i = 0; i < 4; i++) {
    const uint32_t m = lower_named_method(cx, fixture, HOOKS[i]);
    uint32_t h = MIR_NONE;
    if (m != MIR_NONE) {
      h = lower_forwarding_closure(cx, field_ty[1 + i], m);
    } else {
      MirValue p[2];
      LowerFn hook = test_closure_begin(cx, mod, field_ty[1 + i], 0, false, &h, p, 2);
      const MirValue done = fn_result_wrap(&hook, MIR_NONE);
      h = test_fn_finish(&hook, h, true, MFK_CLOSURE, ML_INTERNAL, done, true, "a test function could not be built");
    }
    if (h == MIR_NONE) return MIR_NONE;
    hooks[1 + i] = h;
  }
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[5], fields[6];
  LowerFn fn = test_closure_begin(cx, mod, run->runner_fn, 0, false, &slot, params, 3);
  for (uint32_t i = 0; i < 5; i++) fields[i] = fn_emit0(&fn, MOP_ClosureNew, mir_imm_func(hooks[i]), field_ty[i]);
  fields[5] = closures_list(&fn, tests, count, test_fn, field_ty[5]);
  args[0] = fn_emit(&fn, MOP_TypeNew, fields, 6, mir_imm_type(record->id), rp[0].ty);
  args[1] = mir_b_iconst(&fn.b, file);
  MirValue *idx = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirValue, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) idx[i] = mir_b_iconst(&fn.b, (int64_t)first_index + i);
  args[2] = count == 0 ? mir_b_list_new(&fn.b, MIR_INT, mir_b_iconst(&fn.b, 0))
                       : fn_emit(&fn, MOP_ListLit, idx, count, mir_imm_none(), rp[2].ty);
  if (count == 0) fn_own_result(&fn, args[2]);
  args[3] = params[1];
  args[4] = params[2];
  fn_own_result(&fn, mir_b_call(&fn.b, f_run, args, 5));
  return test_fn_finish(&fn, slot, true, MFK_CLOSURE, ML_INTERNAL, MIR_NONE, true, "a test function could not be built");
}

static bool lower_file_tests(TestRun *run, uint32_t mod, uint32_t *runners, uint32_t *nrunners) {
  const MsModule *tree = run->cx->program->modules.ptr[mod].tree;
  const MsDecl **decls = MS_ARENA_NEW_ARRAY(&run->cx->module->arena, const MsDecl *, (size_t)tree->ndecls + 1);
  uint32_t count = 0;
  for (uint32_t i = 0; i < tree->ndecls; i++) if (tree->decls[i]->kind == MS_D_TEST && tree->decls[i]->u.test.bench == run->bench) decls[count++] = tree->decls[i];
  if (count == 0) return true;
  const uint32_t first = run->next_index;
  run->next_index += count;
  const MsSymbolId f_sym = find_scope_symbol(run->cx->program, mod, "make_fixture");
  const bool has_f = f_sym != 0 && run->cx->program->symbols.ptr[f_sym].kind == MS_SYMBOL_FN && run->cx->program->symbols.ptr[f_sym].ty != MS_TY_NONE;
  uint32_t runner = MIR_NONE;
  if (has_f) {
    runner = lower_fixture_runner(run, mod, *nrunners, f_sym, decls, count, first);
  } else {
    const uint32_t *tests = lower_test_list(run, mod, decls, count, run->test_fn, MS_TY_NONE);
    const MirParam *plain = run->cx->module->funcs.ptr[run->plain].params;
    if (tests != NULL) runner = lower_runner_call(run, mod, run->plain, *nrunners, tests, count, first, run->test_fn, plain[1].ty, plain[2].ty, NULL, 0);
  }
  runners[(*nrunners)++] = runner;
  return runner != MIR_NONE;
}

static bool lower_blocks(MsCheckProgram *program, MirModule *module, MsStrBuild *error, bool bench) {
  Lower cx;
  lower_init(&cx, program, module, error);
  TestRun run = {.cx = &cx, .bench = bench};
  const MsSymbolId p_sym = module_symbol(program, "internal/test/runner.ms", "run_plain_file");
  const MsSymbolId f_sym = module_symbol(program, "internal/test/runner.ms", "run_test_files");
  run.plain = p_sym != 0 ? lower_sym_inst(&cx, p_sym, NULL, 0)
                         : ((void)lower_fail(&cx, "the test runner `run_plain_file` is not loaded"), MIR_NONE);
  run.run_files = run.plain == MIR_NONE ? MIR_NONE
                  : f_sym != 0          ? lower_sym_inst(&cx, f_sym, NULL, 0)
                                        : ((void)lower_fail(&cx, "the test runner `run_test_files` is not loaded"), MIR_NONE);
  bool ok = run.run_files != MIR_NONE;
  if (ok && bench) {
    const MsSymbolId drv = module_symbol(program, "test/bench.ms", "run_bench_block");
    run.driver = drv != 0 ? lower_sym_inst(&cx, drv, NULL, 0) : MIR_NONE;
    run.fixture_driver = module_symbol(program, "test/bench.ms", "run_bench_fixture");
    ok = (drv != 0 || lower_fail(&cx, "the bench driver @std/test/bench.ms is not loaded")) && run.driver != MIR_NONE && run.fixture_driver != 0;
  }
  if (ok) {
    const MirFunc files_fn = module->funcs.ptr[run.run_files];
    run.runner_fn = mir_ty_data(module, files_fn.params[0].ty)->elem;
    run.test_fn = mir_ty_data(module, module->funcs.ptr[run.plain].params[1].ty)->elem;
    uint32_t *runners = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, (size_t)program->user_modules + 1);
    uint32_t nrunners = 0;
    for (uint32_t i = 0; ok && i < program->user_modules; i++) ok = lower_file_tests(&run, i, runners, &nrunners);
    if (ok) {
      MirParam none = {0};
      MirFunc entry;
      mir_func_init(module, &entry, mir_name(module, ms_span_of_text("main.tests")), &none, 0, files_fn.ret);
      const uint32_t slot = mir_add_func(module, &entry);
      const MirFunc reserved = module->funcs.ptr[slot];
      LowerFn fn = lower_fn_begin(&cx, 0, &reserved, MFK_NORMAL, 0, false);
      const MirValue result = mir_b_call1(&fn.b, run.run_files, closures_list(&fn, runners, nrunners, run.runner_fn, files_fn.params[0].ty));
      fn_own_result(&fn, result);
      mir_b_disown(&fn.b, result);
      module->entry = test_fn_finish(&fn, slot, true, MFK_NORMAL, ML_EXPORT, result, true, "the test entry could not be built");
      ok = module->entry != MIR_NONE && lower_pending(&cx);
    }
  }
  lower_release(&cx);
  return ok && !cx.failed;
}

bool ms_lower_tests(MsCheckProgram *program, MirModule *module, MsStrBuild *error) { return lower_blocks(program, module, error, false); }
bool ms_lower_benches(MsCheckProgram *program, MirModule *module, MsStrBuild *error) { return lower_blocks(program, module, error, true); }
