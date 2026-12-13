/* compiler/lower/lower_file.c: deterministic vtable type IDs and test/bench entry lowering. */
#include "compiler/lower/lower_internal.h"
#include "base/sha256.h"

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

static MsSymbolId find_scope_symbol(const MsCheckProgram *program, uint32_t module, const char *name) {
  MsName id = MS_NAME_EMPTY;
  if (!ms_names_find(program->names, ms_span_of_text(name), &id)) return 0;
  const MsSymbolId *found = ms_scope_get(&program->modules.ptr[module].scope, id);
  return found != NULL ? *found : 0;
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

static MirValue indices_list(LowerFn *fn, uint32_t count, uint32_t first_index, MirTy indices_ty) {
  if (count == 0) {
    const MirValue fresh = mir_b_list_new(&fn->b, MIR_INT, mir_b_iconst(&fn->b, 0));
    fn_own_result(fn, fresh);
    return fresh;
  }
  MirValue *idx = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) idx[i] = mir_b_iconst(&fn->b, (int64_t)first_index + i);
  return fn_emit(fn, MOP_ListLit, idx, count, mir_imm_none(), indices_ty);
}

static uint32_t lower_runner_call(TestRun *run, uint32_t mod, uint32_t driver, uint32_t file, const uint32_t *tests,
                                  uint32_t count, uint32_t first_index, MirTy test_fn, MirTy closures_ty, MirTy indices_ty) {
  Lower *cx = run->cx;
  uint32_t slot = MIR_NONE;
  MirValue params[3], args[5];
  LowerFn fn = test_closure_begin(cx, mod, run->runner_fn, 0, false, &slot, params, 3);
  args[0] = mir_b_iconst(&fn.b, file);
  args[1] = closures_list(&fn, tests, count, test_fn, closures_ty);
  args[2] = indices_list(&fn, count, first_index, indices_ty);
  args[3] = params[1];
  args[4] = params[2];
  fn_own_result(&fn, mir_b_call(&fn.b, driver, args, 5));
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
  args[2] = indices_list(&fn, count, first_index, rp[2].ty);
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
    if (tests != NULL) runner = lower_runner_call(run, mod, run->plain, *nrunners, tests, count, first, run->test_fn, plain[1].ty, plain[2].ty);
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
