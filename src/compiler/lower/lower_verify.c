/* compiler/lower/lower_verify.c: lowers user functions, methods, `verify` blocks, type `invariant()` /
 * `transition(next)` laws, and `fn var T.*` mutating methods into one MirModule for Lean 4 verification. */
#include "compiler/lower/lower_internal.h"

static bool is_user_non_generic_fn(const MsSymbol *sym) {
  if (sym->decl == NULL || sym->decl->kind != MS_D_FN) return false;
  const MsFunc *fn = &sym->decl->u.fn;
  return !fn->external && !fn->bodiless && !fn->deferred && sym->var_count == 0 && sym->ty != MS_TY_NONE;
}

static bool is_user_non_generic_method(const MsCheckProgram *program, const MsMethodEntry *m) {
  if (m->module >= program->user_modules || m->source == NULL) return false;
  const MsFunc *fn = &m->source->func;
  return !fn->external && !fn->bodiless && !fn->deferred && m->variables.len == 0 && m->ty != MS_TY_NONE;
}

static uint32_t returned_type_def(const MsCheckProgram *p, MsTy fn_ty) {
  const MsTyTable *t = &p->types;
  if (ms_ty_kind(t, fn_ty) != MS_TY_FUNCTION) return 0;
  MsTy res = ms_ty_result(t, fn_ty);
  const MsTyRow *r = ms_ty_row(t, res);
  if ((r->builtin == MS_BUILTIN_Nullable || r->builtin == MS_BUILTIN_Result) && r->arg_count >= 1) {
    res = ms_ty_args(t, res)[0];
    r = ms_ty_row(t, res);
  }
  return r->kind == MS_TY_TYPE ? r->def : 0;
}

static MsVerifyLawMir *find_or_add_law(MsVerifyLowered *out, const MsCheckProgram *p, Lower *cx,
                                       uint32_t def, uint32_t mod, MsTy ty) {
  for (uint32_t i = 0; i < out->nlaws; i++) {
    if (out->laws[i].def == def) return &out->laws[i];
  }
  const LowerSubst empty = {0};
  const MsTyRow *row = ms_ty_row(&p->types, ty);
  MsVerifyLawMir *law = &out->laws[out->nlaws++];
  *law = (MsVerifyLawMir){
      .def = def,
      .module = mod,
      .mir_ty = lower_type(cx, &empty, ty),
      .type_name = mir_name(cx->module, ms_names_span(p->names, row->name)),
      .invariant_fn = MIR_NONE,
      .transition_fn = MIR_NONE,
  };
  return law;
}

static bool is_exact_invariant(const MsCheckProgram *p, const MsMethodEntry *m) {
  const MsFunc *fn = &m->source->func;
  if (m->source->mutating || m->source->consuming || m->source->holding) return false;
  if (!ms_span_is_text(ms_names_span(p->names, fn->name), "invariant")) return false;
  return ms_ty_param_count(&p->types, m->ty) == 0 && ms_ty_is(&p->types, ms_ty_result(&p->types, m->ty), MS_BUILTIN_Bool);
}

static bool is_exact_transition(const MsCheckProgram *p, const MsMethodEntry *m) {
  const MsFunc *fn = &m->source->func;
  if (m->source->mutating || m->source->consuming || m->source->holding) return false;
  if (!ms_span_is_text(ms_names_span(p->names, fn->name), "transition")) return false;
  if (ms_ty_param_count(&p->types, m->ty) != 1) return false;
  if (!ms_ty_is(&p->types, ms_ty_result(&p->types, m->ty), MS_BUILTIN_Bool)) return false;
  const MsTyParam *p0 = &ms_ty_params(&p->types, m->ty)[0];
  return p0->ty == m->receiver && (p0->flags & (MS_PARAM_VAR | MS_PARAM_HOLD)) == 0;
}

static void push_unique(uint32_t *arr, uint32_t *count, uint32_t fid) {
  if (fid == MIR_NONE) return;
  for (uint32_t i = 0; i < *count; i++) {
    if (arr[i] == fid) return;
  }
  arr[(*count)++] = fid;
}

bool ms_lower_verify(MsCheckProgram *program, uint32_t entry_module, MirModule *module,
                     MsVerifyLowered *out, MsStrBuild *error) {
  *out = (MsVerifyLowered){0};
  Lower cx;
  lower_init(&cx, program, module, error);
  cx.verify_mode = true;

  if (entry_module < program->modules.len) {
    MsSpan stem = ms_names_span(program->names, program->modules.ptr[entry_module].file);
    for (size_t at = stem.len; at > 0; at--) {
      if (stem.ptr[at - 1] == '/' || stem.ptr[at - 1] == '\\') {
        stem = (MsSpan){stem.ptr + at, stem.len - at};
        break;
      }
    }
    if (stem.len > 3 && ms_span_is_text((MsSpan){stem.ptr + stem.len - 3, 3}, ".ms")) stem.len -= 3;
    module->name = mir_name(module, stem);
  }

  /* Upper bounds for flat arena tables. */
  uint32_t max_blocks = 0, max_laws = 0, max_user = 0;
  for (uint32_t m = 0; m < program->user_modules; m++) {
    const MsModule *tree = program->modules.ptr[m].tree;
    for (uint32_t i = 0; i < tree->ndecls; i++) {
      if (tree->decls[i]->kind == MS_D_TEST && tree->decls[i]->u.test.verify) max_blocks++;
      else if (tree->decls[i]->kind == MS_D_TYPE) max_laws++;
    }
  }
  max_user = (uint32_t)program->symbols.len + (uint32_t)program->methods.len + max_blocks + 1;
  out->blocks = MS_ARENA_NEW_ARRAY(&module->arena, MsVerifyBlockMir, (size_t)max_blocks + 1);
  out->laws = MS_ARENA_NEW_ARRAY(&module->arena, MsVerifyLawMir, (size_t)max_laws + 1);
  out->user_funcs = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, (size_t)max_user + 1);

  bool ok = true;

  /* 1. Discover and lower `invariant()` and `transition(next)` methods on user types. */
  for (size_t i = 0; ok && i < program->methods.len; i++) {
    const MsMethodEntry *m = &program->methods.ptr[i];
    if (!is_user_non_generic_method(program, m)) continue;
    const MsTyRow *recv = ms_ty_row(&program->types, m->receiver);
    if (recv->kind != MS_TY_TYPE || recv->def == 0) continue;
    if (is_exact_invariant(program, m)) {
      const uint32_t fid = lower_method_function(&cx, m, m->receiver, NULL, 0, m->ty, NULL, 0, false);
      if (fid != MIR_NONE) {
        MsVerifyLawMir *law = find_or_add_law(out, program, &cx, recv->def, m->module, m->receiver);
        law->invariant_fn = fid;
        push_unique(out->user_funcs, &out->nuser_funcs, fid);
      }
    } else if (is_exact_transition(program, m)) {
      const uint32_t fid = lower_method_function(&cx, m, m->receiver, NULL, 0, m->ty, NULL, 0, false);
      if (fid != MIR_NONE) {
        MsVerifyLawMir *law = find_or_add_law(out, program, &cx, recv->def, m->module, m->receiver);
        law->transition_fn = fid;
        push_unique(out->user_funcs, &out->nuser_funcs, fid);
      }
    }
  }

  /* Allocate per-law mutator and constructor lists. */
  const uint32_t cap_mut = (uint32_t)program->methods.len + 1;
  const uint32_t cap_ctor = (uint32_t)program->symbols.len + (uint32_t)program->methods.len + 1;
  for (uint32_t i = 0; i < out->nlaws; i++) {
    out->laws[i].mut_methods = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, cap_mut);
    out->laws[i].constructors = MS_ARENA_NEW_ARRAY(&module->arena, uint32_t, cap_ctor);
  }

  /* 2. Lower all non-generic user free functions and link constructors of invariant types. */
  for (size_t i = 1; ok && i < program->symbols.len; i++) {
    const MsSymbol *sym = &program->symbols.ptr[i];
    if (sym->module >= program->user_modules || !is_user_non_generic_fn(sym)) continue;
    LowerTarget target = lower_symbol_target(&cx, (MsSymbolId)i);
    const uint32_t fid = lower_instance(&cx, &target, NULL, 0, NULL);
    if (fid == MIR_NONE) { ok = false; break; }
    push_unique(out->user_funcs, &out->nuser_funcs, fid);
    const uint32_t rdef = returned_type_def(program, sym->ty);
    if (rdef != 0) {
      for (uint32_t k = 0; k < out->nlaws; k++) {
        if (out->laws[k].def == rdef && out->laws[k].invariant_fn != MIR_NONE) {
          push_unique(out->laws[k].constructors, &out->laws[k].nconstructors, fid);
        }
      }
    }
  }

  /* 3. Lower all non-generic user methods, link `fn var T.*` mutators, and link factory constructors. */
  for (size_t i = 0; ok && i < program->methods.len; i++) {
    const MsMethodEntry *m = &program->methods.ptr[i];
    if (!is_user_non_generic_method(program, m)) continue;
    const uint32_t fid = lower_method_function(&cx, m, m->receiver, NULL, 0, m->ty, NULL, 0, false);
    if (fid == MIR_NONE) { ok = false; break; }
    push_unique(out->user_funcs, &out->nuser_funcs, fid);
    if (m->source->mutating) {
      const MsTyRow *recv = ms_ty_row(&program->types, m->receiver);
      if (recv->kind == MS_TY_TYPE && recv->def != 0) {
        for (uint32_t k = 0; k < out->nlaws; k++) {
          if (out->laws[k].def == recv->def) {
            push_unique(out->laws[k].mut_methods, &out->laws[k].nmut_methods, fid);
          }
        }
      }
    }
    const uint32_t rdef = returned_type_def(program, m->ty);
    if (rdef != 0) {
      for (uint32_t k = 0; k < out->nlaws; k++) {
        if (out->laws[k].def == rdef && out->laws[k].invariant_fn != MIR_NONE) {
          push_unique(out->laws[k].constructors, &out->laws[k].nconstructors, fid);
        }
      }
    }
  }

  /* 4. Lower all user `verify "name" { ... }` blocks via HIR lowering. */
  if (ok && max_blocks > 0) {
    HirProgram *hir = ms_hir_attach(program);
    const LowerSubst empty = {0};
    for (uint32_t m = 0; ok && m < program->user_modules; m++) {
      const MsModule *tree = program->modules.ptr[m].tree;
      for (uint32_t i = 0; ok && i < tree->ndecls; i++) {
        const MsDecl *d = tree->decls[i];
        if (d->kind != MS_D_TEST || !d->u.test.verify) continue;
        const HirFunc *hfn = hir != NULL ? ms_hir_find_func(hir, m, d->id) : NULL;
        const MirTy mir_res = hfn != NULL && hfn->ret != MS_TY_NONE ? lower_type(&cx, &empty, hfn->ret) : MIR_VOID;
        const MirTy verify_fn_ty = mir_ty_fn(module, NULL, 0, mir_res, 0, false);
        const uint32_t fid = lower_hir_try_test(&cx, m, d, verify_fn_ty);
        if (fid == MIR_NONE) { ok = false; break; }
        out->blocks[out->nblocks++] = (MsVerifyBlockMir){
            .func = fid,
            .module = m,
            .name = ms_arena_copy(&module->arena, d->u.test.name),
            .pos = d->pos,
        };
        push_unique(out->user_funcs, &out->nuser_funcs, fid);
      }
    }
  }

  if (ok) ok = lower_pending(&cx);
  lower_release(&cx);
  return ok && !cx.failed;
}
