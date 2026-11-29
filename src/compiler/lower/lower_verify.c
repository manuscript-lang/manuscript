/* compiler/lower/lower_verify.c: lowers user `verify` blocks, type `invariant()` / `transition(next)`
 * methods, and `fn var T.*` methods on verified types into Raw MIR for the SMT verifier. */
#include "base/message.h"
#include "compiler/lower/lower.h"
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_analysis.h"

static LowerTarget method_entry_target(const MsMethodEntry *entry) {
  LowerTarget out = {entry->module,
                     entry->source->id,
                     &entry->source->func,
                     entry->source->func.name,
                     entry->ty,
                     {NULL, 0},
                     entry->variables.ptr,
                     (uint32_t)entry->variables.len,
                     entry->receiver,
                     (uint8_t)((entry->source->mutating ? MS_PARAM_VAR : 0) |
                               (entry->source->consuming ? MS_PARAM_MOVE : 0)),
                     false};
  return out;
}

static uint32_t lower_verify_block(Lower *cx, uint32_t module_index, const MsDecl *decl, uint32_t idx) {
  MsName fname = mir_name(cx->module, ms_message_format(&cx->module->arena, "verify_%u", idx));
  MirParam none = {0};
  MirFunc reserved;
  mir_func_init(cx->module, &reserved, fname, &none, 0, MIR_VOID);
  uint32_t slot = mir_add_func(cx->module, &reserved);

  LowerFn fn = {.cx = cx,
                .facts = &cx->program->modules.ptr[module_index].facts,
                .module_index = module_index,
                .file = lower_file(cx, module_index),
                .ret = MIR_VOID};
  mir_b_init(&fn.b, cx->module, fname, NULL, 0, MIR_VOID);
  fn.b.func.kind = MFK_NORMAL;
  fn.b.func.loc = (MirLoc){fn.file, decl->pos.line, decl->pos.column, 0};
  (void)fn_scope_begin(&fn);
  fn.nvars = fn.facts->local_counts != NULL ? fn.facts->local_counts[decl->id] : 0;
  fn.vars = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirVar, (size_t)fn.nvars + 1);
  fn.local_owns = MS_ARENA_NEW_ARRAY(&cx->module->arena, uint8_t, (size_t)fn.nvars + 1);
  fn_init_closing(&fn);
  fn_find_shared(&fn, decl->u.test.body);
  bool ok = fn_stmts(&fn, decl->u.test.body);
  if (!fn.terminated) {
    fn_scope_unwind(&fn, 0);
    mir_b_ret(&fn.b, MIR_NONE);
  }
  MirFunc built;
  if (!mir_b_into_func(&fn.b, &built) || !ok || fn.failed) {
    return MIR_NONE;
  }
  built.linkage = ML_INTERNAL;
  built.display = mir_name(cx->module,
                           ms_message_format(&cx->module->arena, "verify %S", decl->u.test.name, (MsSpan){0}));
  mir_func_release(&cx->module->funcs.ptr[slot]);
  cx->module->funcs.ptr[slot] = built;
  return slot;
}

static bool is_verify_stdlib_module(const MsCheckProgram *program, uint32_t module_index) {
  if (module_index >= program->modules.len) {
    return false;
  }
  MsSpan path = ms_names_span(program->names, program->modules.ptr[module_index].file);
  return ms_span_ends_with_text(path, "test/verify.ms");
}

/* The lowering target of the free function declared at `node` of `module`, when it is not generic. */
static bool function_target(const Lower *cx, uint32_t module, uint32_t node, LowerTarget *out, MsPos *pos) {
  for (size_t i = 1; i < cx->program->symbols.len; i++) {
    const MsSymbol *sym = &cx->program->symbols.ptr[i];
    if (sym->module == module && sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->id == node) {
      *out = lower_symbol_target(cx, (MsSymbolId)i);
      *pos = sym->decl->pos;
      return out->nvariables == 0;
    }
  }
  return false;
}

bool ms_lower_verify(MsCheckProgram *program, MirModule *module, const MsNodeRef *builders, uint32_t nbuilders,
                     MsVerifyLowered *out, MsStrBuild *error) {
  *out = (MsVerifyLowered){0};
  Lower cx;
  lower_init(&cx, program, module, error);

  /* Count upper bounds for flat arena arrays. */
  uint32_t max_blocks = 0, max_types = 0, max_muts = 0;
  for (uint32_t m = 0; m < program->user_modules; m++) {
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      if (tree->decls[i]->kind == MS_D_TEST && tree->decls[i]->u.test.verify) {
        max_blocks++;
      } else if (tree->decls[i]->kind == MS_D_TYPE) {
        max_types++;
      }
    }
  }
  for (size_t i = 0; i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    if (e->module < program->user_modules && e->source != NULL && e->source->mutating) {
      max_muts++;
    }
  }

  out->blocks = MS_ARENA_NEW_ARRAY(&module->arena, MsVerifyBlockMir, (size_t)max_blocks + 1);
  out->types = MS_ARENA_NEW_ARRAY(&module->arena, MsVerifyTypeMir, (size_t)max_types + 1);
  out->mut_methods = MS_ARENA_NEW_ARRAY(&module->arena, MsVerifyMutMethodMir, (size_t)max_muts + 1);
  out->builders = MS_ARENA_NEW_ARRAY(&module->arena, MsVerifyMutMethodMir, (size_t)nbuilders + 1);

  /* 1. Lower every user `verify` block. */
  bool ok = true;
  for (uint32_t m = 0; ok && m < program->user_modules; m++) {
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; ok && i < tree->ndecls; i++) {
      const MsDecl *d = tree->decls[i];
      if (d->kind != MS_D_TEST || !d->u.test.verify) {
        continue;
      }
      uint32_t fid = lower_verify_block(&cx, m, d, out->nblocks);
      if (fid == MIR_NONE) {
        ok = false;
        break;
      }
      out->blocks[out->nblocks++] = (MsVerifyBlockMir){
          .func_id = fid, .module_index = m, .name = d->u.test.name, .pos = d->pos};
    }
  }

  /* 2. Lower every verified type's `invariant()`, `transition(next)`, and `fn var T.*` methods. */
  for (size_t i = 0; ok && i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    if (e->module >= program->user_modules || e->source == NULL || e->source->func.external ||
        e->variables.len != 0) {
      continue;
    }
    MsSpan mname = ms_names_span(program->names, e->source->func.name);
    bool is_inv = ms_span_is_text(mname, "invariant");
    bool is_trans = ms_span_is_text(mname, "transition");
    if (!is_inv && !is_trans) {
      continue;
    }
    MirTy mty = lower_type(&cx, NULL, e->receiver);
    if (mty == MIR_VOID || cx.failed) {
      continue;
    }
    /* Find or create MsVerifyTypeMir entry for mty. */
    uint32_t tidx = UINT32_MAX;
    for (uint32_t t = 0; t < out->ntypes; t++) {
      if (out->types[t].mir_ty == mty) {
        tidx = t;
        break;
      }
    }
    if (tidx == UINT32_MAX) {
      const MirTyData *td = mir_ty_data(module, mty);
      MsSpan tname = (td->kind == MK_TYPE && td->id < module->type_defs.len)
                         ? ms_names_span(&module->names, module->type_defs.ptr[td->id].name)
                         : ms_span_of_text("T");
      tidx = out->ntypes++;
      out->types[tidx] = (MsVerifyTypeMir){.mir_ty = mty,
                                           .module_index = e->module,
                                           .type_name = tname,
                                           .inv_fn = MIR_NONE,
                                           .trans_fn = MIR_NONE};
    }
    LowerTarget tgt = method_entry_target(e);
    uint32_t fid = lower_instance(&cx, &tgt, NULL, 0, NULL);
    if (fid == MIR_NONE) {
      ok = false;
      break;
    }
    if (is_inv) {
      out->types[tidx].inv_fn = fid;
      out->types[tidx].inv_pos = e->source->pos;
    } else {
      out->types[tidx].trans_fn = fid;
      out->types[tidx].trans_pos = e->source->pos;
    }
  }

  for (size_t i = 0; ok && i < program->methods.len; i++) {
    const MsMethodEntry *e = &program->methods.ptr[i];
    if (e->module >= program->user_modules || e->source == NULL || !e->source->mutating ||
        e->source->func.external || e->variables.len != 0) {
      continue;
    }
    MsSpan mname = ms_names_span(program->names, e->source->func.name);
    if (ms_span_is_text(mname, "invariant") || ms_span_is_text(mname, "transition")) {
      continue;
    }
    MirTy mty = lower_type(&cx, NULL, e->receiver);
    uint32_t tidx = UINT32_MAX;
    for (uint32_t t = 0; t < out->ntypes; t++) {
      if (out->types[t].mir_ty == mty) {
        tidx = t;
        break;
      }
    }
    if (tidx == UINT32_MAX) {
      continue;
    }
    LowerTarget tgt = method_entry_target(e);
    uint32_t fid = lower_instance(&cx, &tgt, NULL, 0, NULL);
    if (fid == MIR_NONE) {
      ok = false;
      break;
    }
    out->mut_methods[out->nmut_methods++] = (MsVerifyMutMethodMir){
        .func_id = fid, .type_idx = tidx, .module_index = e->module, .name = mname, .pos = e->source->pos};
  }

  /* Functions that build a law-bearing value: the verifier proves the invariant of every value they build. A generic
   * one keeps func_id MIR_NONE, which the verifier reports as unverified. */
  for (uint32_t i = 0; ok && i < nbuilders; i++) {
    const MsMethodEntry *e = ms_check_method_at(program, builders[i].module, builders[i].node);
    LowerTarget tgt;
    bool lowerable;
    MsName name;
    MsPos pos;
    if (e != NULL) {
      tgt = method_entry_target(e);
      lowerable = e->variables.len == 0;
      name = e->source->func.name;
      pos = e->source->pos;
    } else {
      tgt = (LowerTarget){0};
      pos = (MsPos){0};
      lowerable = function_target(&cx, builders[i].module, builders[i].node, &tgt, &pos);
      name = tgt.name;
    }
    uint32_t fid = MIR_NONE;
    if (lowerable) {
      fid = lower_instance(&cx, &tgt, NULL, 0, NULL);
      if (fid == MIR_NONE) {
        ok = false;
        break;
      }
    }
    out->builders[out->nbuilders++] = (MsVerifyMutMethodMir){.func_id = fid,
                                                            .type_idx = UINT32_MAX,
                                                            .module_index = builders[i].module,
                                                            .name = ms_names_span(program->names, name),
                                                            .pos = pos};
  }

  /* 3. Lower all transitive callees, generics, defaults, and pure stdlib functions. */
  ok = ok && lower_pending(&cx);

  /* 4. Tag @std/test/verify.ms intrinsic MIR functions by exact module + name. */
  out->nintrinsics = (uint32_t)module->funcs.len;
  out->intrinsics = MS_ARENA_NEW_ARRAY(&module->arena, uint8_t, (size_t)out->nintrinsics + 1);
  for (size_t i = 0; i < cx.instances.len; i++) {
    const LowerInstance *inst = &cx.instances.ptr[i];
    if (inst->func >= out->nintrinsics || !is_verify_stdlib_module(program, inst->target.module)) {
      continue;
    }
    MsSpan n = ms_names_span(program->names, inst->target.name);
    if (ms_span_is_text(n, "given")) {
      out->intrinsics[inst->func] = MS_LVINT_GIVEN;
    } else if (ms_span_is_text(n, "require")) {
      out->intrinsics[inst->func] = MS_LVINT_REQUIRE;
    } else if (ms_span_is_text(n, "prove")) {
      out->intrinsics[inst->func] = MS_LVINT_PROVE;
    }
  }

  lower_release(&cx);
  return ok && !cx.failed;
}
