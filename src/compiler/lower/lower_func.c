/* compiler/lower/lower_func.c: lowering driver, instance reservation, shared/narrowed body prescan, and main.entry. */
#include <stdio.h>
#include "base/env.h"
#include "base/fatal.h"
#include "compiler/lower/lower_internal.h"

uint32_t lower_file(Lower *cx, uint32_t module) {
  while (cx->files.len <= module) mir_idlist_push(&cx->files, MIR_NONE);
  if (cx->files.ptr[module] == MIR_NONE) {
    cx->files.ptr[module] = mir_add_file(cx->module, ms_names_span(cx->program->names, cx->program->modules.ptr[module].file));
  }
  return cx->files.ptr[module];
}

static void collect_variables(const MsTyTable *types, MsTy ty, MsTy *out, uint32_t *count, uint32_t cap) {
  if (ty == MS_TY_NONE || !ms_ty_has_variable(types, ty)) return;
  if (ms_ty_kind(types, ty) == MS_TY_VARIABLE) {
    for (uint32_t i = 0; i < *count; i++) if (out[i] == ty) return;
    if (*count < cap) out[(*count)++] = ty;
    return;
  }
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) collect_variables(types, ms_ty_args(types, ty)[i], out, count, cap);
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) collect_variables(types, ms_ty_params(types, ty)[i].ty, out, count, cap);
  collect_variables(types, ms_ty_result(types, ty), out, count, cap);
}

LowerTarget lower_symbol_target(const Lower *cx, MsSymbolId symbol) {
  const MsSymbol *entry = &cx->program->symbols.ptr[symbol];
  LowerTarget target = {.module = entry->module, .node = entry->decl->id, .func = &entry->decl->u.fn, .name = entry->name, .ty = entry->ty, .receiver = MS_TY_NONE};
  MsTy found[16];
  uint32_t count = 0;
  collect_variables(&cx->program->types, entry->ty, found, &count, 16);
  if (count > 0) {
    MsTy *vars = MS_ARENA_NEW_ARRAY(&cx->program->arena, MsTy, count);
    __builtin_memcpy(vars, found, count * sizeof(MsTy));
    target.variables = vars;
    target.nvariables = count;
  }
  return target;
}

static bool decl_variables(Lower *cx, const LowerTarget *target, MsTy *out, uint32_t count) {
  const MsFacts *facts = &cx->program->modules.ptr[target->module].facts;
  if (target->variables != NULL && target->nvariables == count) {
    __builtin_memcpy(out, target->variables, count * sizeof(MsTy));
    return true;
  }
  const uint32_t outer = target->outer.len;
  if (target->func == NULL || outer + target->func->type_params.len != count) {
    return lower_fail(cx, "a generic function was used with the wrong number of type arguments");
  }
  for (uint32_t i = 0; i < count; i++) {
    const MsTypeParam *p = i < outer ? target->outer.ptr[i] : target->func->type_params.ptr[i - outer];
    out[i] = ms_facts_type(facts, p->id);
    if (out[i] == MS_TY_NONE) return lower_fail(cx, "the checker left a type parameter untyped");
  }
  return true;
}

static void instance_key(const Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs, MsStrBuild *out) {
  ms_strbuild_append_u64(out, target->module);
  ms_strbuild_append_byte(out, '.');
  ms_strbuild_append_u64(out, target->node);
  if (target->receiver != MS_TY_NONE) { ms_strbuild_append_byte(out, '@'); ms_strbuild_append_u64(out, target->receiver); }
  for (uint32_t i = 0; i < nargs; i++) { ms_strbuild_append_byte(out, i == 0 ? ':' : ','); ms_strbuild_append_u64(out, args[i]); }
  if (lower_target_place(cx, target) && !target->place) ms_strbuild_append_byte(out, 'r');
}

static MsName instance_name(Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs) {
  MsStrBuild text = ms_strbuild_new();
  ms_strbuild_append(&text, ms_names_span(cx->program->names, target->name));
  for (uint32_t i = 0; i < nargs; i++) {
    ms_strbuild_append_byte(&text, i == 0 ? '[' : ',');
    lower_type_text(cx, NULL, args[i], &text);
  }
  ms_strbuild_append_text(&text, nargs > 0 ? "]" : "");
  if (lower_target_place(cx, target) && !target->place) ms_strbuild_append_text(&text, ".read");
  const MsName name = mir_name(cx->module, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return name;
}

MsName lower_trace_name(Lower *cx, MsTy receiver, MsName declared_name) {
  const MsSpan declared = ms_names_span(cx->program->names, declared_name);
  if (receiver == MS_TY_NONE) return mir_name(cx->module, declared);
  MsStrBuild text = ms_strbuild_new();
  lower_type_text(cx, NULL, receiver, &text);
  MsSpan head = ms_strbuild_span(&text);
  for (size_t i = 0; i < head.len; i++) if (head.ptr[i] == '[') { head.len = i; break; }
  if (head.len > 0 && head.ptr[head.len - 1] == '?') head = ms_span_of_text("Nullable");
  const MsName name = lower_fmt_name(cx, "%.*s.%.*s", (int)head.len, (const char *)head.ptr, (int)declared.len, (const char *)declared.ptr);
  ms_strbuild_free(&text);
  return name;
}

enum { LOWER_MAX_PARAMS = 33 };

/* The parameters of `target` as this instance has them: a generic `value T` takes nothing of an Int, as a plain method does not. */
static uint32_t target_params(const Lower *cx, const LowerTarget *target, const LowerSubst *subst, MsTyParam *out) {
  MsTyTable *types = &cx->program->types;
  uint32_t count = 0;
  if (target->receiver != MS_TY_NONE) out[count++] = (MsTyParam){0, target->receiver, target->receiver_flags};
  const uint32_t declared = (uint32_t)ms_ty_param_count(types, target->ty);
  for (uint32_t i = 0; i < declared && count < LOWER_MAX_PARAMS; i++) {
    MsTyParam p = ms_ty_params(types, target->ty)[i];
    p.flags = ms_ty_param_flags(types, p.flags, ms_ty_subst(types, p.ty, subst->vars, subst->args, subst->count));
    out[count++] = p;
  }
  return count;
}

static bool hir_returns_places(Lower *cx, uint32_t module, MsNode node, const MsFunc *func, MsTy result,
                               uint32_t depth, bool boxed);

static bool hir_call_source_check(Lower *cx, const MsFacts *facts, const MsCall *call, const MsExpr *value,
                                  bool check_built) {
  const MsTyTable *types = &cx->program->types;
  const MsTy res = value != NULL ? ms_facts_type(facts, value->id) : MS_TY_NONE;
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].node.node == 0) continue;
    const MsFacts *af = &cx->program->modules.ptr[call->args[i].node.module].facts;
    if (check_built && af != facts) continue;
    const MsTy arg = ms_facts_type(af, call->args[i].node.node);
    bool match = false;
    for (size_t a = 0; arg != MS_TY_NONE && a < ms_ty_arg_count(types, arg); a++) {
      match |= ms_ty_args(types, arg)[a] == res;
    }
    if (!check_built) { if (match) return true; continue; }
    if (!((arg == res && i > 0) || match)) continue;
    const MsExpr *w = value != NULL ? fn_written_arg(value, call->args[i].node.node) : NULL;
    if (w != NULL && w->kind != MS_E_NAME && w->kind != MS_E_MEMBER && w->kind != MS_E_INDEX && w->kind != MS_E_APPLY) {
      return true;
    }
  }
  return false;
}

static bool hir_call_borrows(Lower *cx, const MsFacts *facts, const MsFunc *self, const MsExpr *value, uint32_t depth,
                             bool boxed) {
  const MsCall *call = value != NULL ? ms_facts_call(facts, value->id) : NULL;
  if (call == NULL) return false;
  if (call->callee.kind == MS_REF_NATIVE) {
    return hir_declared_ref_result(cx->program, &call->callee) ||
           (!hir_call_source_check(cx, facts, call, value, true) && hir_call_source_check(cx, facts, call, value, false));
  }
  const MsTyTable *types = &cx->program->types;
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) {
    return call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION &&
           ms_ty_result_ref(types, call->callee_ty) && !hir_call_source_check(cx, facts, call, value, true);
  }
  if (depth >= 4) return false;
  const MsFunc *callee = hir_find_func(cx->program, &call->callee);
  if (callee == self) return true;
  if (callee != NULL && (callee->bodiless || callee->external)) {
    return hir_declared_ref_result(cx->program, &call->callee) ||
           (!hir_call_source_check(cx, facts, call, value, true) && hir_call_source_check(cx, facts, call, value, false));
  }
  if (callee == NULL || !hir_result_is_borrowed(cx->program, call->callee.decl.module, call->callee.decl.node) ||
      (call->callee.kind == MS_REF_METHOD && ms_method_of_func(callee)->consuming)) return false;
  if (call->callee_ty == MS_TY_NONE || ms_ty_kind(types, call->callee_ty) != MS_TY_FUNCTION ||
      ms_ty_param_count(types, call->callee_ty) != callee->params.len) return false;
  for (uint32_t i = 0; i < callee->params.len; i++) {
    if (callee->params.ptr[i]->moving && !ms_ty_is_plain_scalar(types, ms_ty_params(types, call->callee_ty)[i].ty)) {
      return false;
    }
  }
  const MsTy sig = ms_facts_type(&cx->program->modules.ptr[call->callee.decl.module].facts, call->callee.decl.node);
  const MsTy res = sig != MS_TY_NONE && ms_ty_kind(types, sig) == MS_TY_FUNCTION ? ms_ty_result(types, sig) : MS_TY_NONE;
  return !hir_call_source_check(cx, facts, call, value, true) &&
         hir_returns_places(cx, call->callee.decl.module, call->callee.decl.node, callee, res, depth + 1, boxed);
}

static bool hir_place_conv_ok(Lower *cx, const MsFacts *facts, const HirFunc *hfn, HirPlaceId pid, MsNode ast,
                              MsTy result, bool boxed) {
  if (ast == 0 || result == MS_TY_NONE || ms_facts_type(facts, ast) == result) return true;
  const MsConversion *conv = ms_facts_conversion(facts, ast);
  if (conv == NULL || (conv->kind != MS_CONV_OPTIONAL_WRAP && conv->kind != MS_CONV_INTERFACE_VIEW && conv->kind != MS_CONV_NARROW)) {
    return false;
  }
  if (boxed && conv->kind == MS_CONV_OPTIONAL_WRAP) {
    const HirPlace p = hfn->places.ptr[pid];
    if (p.proj_len == 0 || hfn->projs.ptr[p.proj_at + p.proj_len - 1].kind != HP_INDEX ||
        !ms_ty_is(&cx->program->types, hfn->locals.ptr[p.root].ty, MS_BUILTIN_List)) return false;
  }
  if (conv->kind == MS_CONV_INTERFACE_VIEW) {
    const LowerSubst none = {0};
    if (ms_ty_has_variable(&cx->program->types, conv->from) || !mir_needs_drop(cx->module, lower_type(cx, &none, conv->from))) {
      return false;
    }
  }
  return true;
}

static bool hir_val_is_place(Lower *cx, const MsFacts *facts, const HirFunc *hfn, const MsFunc *self, HirPlaceId pid,
                             MsNode ast, MsTy result, uint32_t depth, bool boxed, bool *non_null) {
  if (pid >= hfn->places.len || depth > 8) return false;
  if (!hir_place_conv_ok(cx, facts, hfn, pid, ast, result, boxed)) { *non_null = true; return false; }
  const HirPlace p = hfn->places.ptr[pid];
  if (p.proj_len > 0 || (hfn->locals.ptr[p.root].flags & HIR_LF_TEMP) == 0) { *non_null = true; return true; }
  uint32_t defs = 0;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirBlockData *bb = &hfn->blocks.ptr[bi];
    for (size_t si = 0; si < bb->stmts.len; si++) {
      const HirStmt s = bb->stmts.ptr[si];
      if (s.kind != HS_ASSIGN || s.dst >= hfn->places.len || hfn->places.ptr[s.dst].root != p.root) continue;
      defs++;
      if (s.rvalue.kind == HRV_CONST_VOID) continue;
      if (s.rvalue.kind == HRV_USE) {
        if (!hir_val_is_place(cx, facts, hfn, self, s.rvalue.a.place, s.rvalue.a.ast, result, depth + 1, boxed, non_null)) {
          return false;
        }
        continue;
      }
      *non_null = true;
      return false;
    }
    const HirTerm t = bb->term;
    if (t.kind == HT_CALL && t.dst < hfn->places.len && hfn->places.ptr[t.dst].root == p.root) {
      defs++;
      *non_null = true;
      if (t.expr != NULL && hir_native_get(cx->program, facts, t.expr) != HIR_NATIVE_GET_NONE &&
          ms_ty_is(&cx->program->types, ms_facts_type(facts, t.expr->id), MS_BUILTIN_Nullable)) continue;
      if (!hir_call_borrows(cx, facts, self, t.expr, depth, boxed)) return false;
    }
  }
  return defs > 0;
}

static bool hir_returns_places(Lower *cx, uint32_t module, MsNode node, const MsFunc *func, MsTy result,
                               uint32_t depth, bool boxed) {
  const HirFunc *hfn = ms_hir_find_func(ms_hir_attach(cx->program), module, node);
  if (hfn == NULL) return false;
  const MsFacts *facts = &cx->program->modules.ptr[module].facts;
  bool any_non_null = false;
  for (size_t bi = 0; bi < hfn->blocks.len; bi++) {
    const HirTerm t = hfn->blocks.ptr[bi].term;
    if (t.kind != HT_RETURN || t.value.place >= hfn->places.len) continue;
    bool nn = false;
    if (!hir_val_is_place(cx, facts, hfn, func, t.value.place, t.value.ast, result, depth, boxed, &nn)) return false;
    any_non_null |= nn;
  }
  return any_non_null;
}

static bool borrows_result(Lower *cx, const LowerTarget *target, const LowerSubst *subst, MirTy ret,
                           const MirParam *params, uint32_t count) {
  const MirTyData *rd = mir_ty_data(cx->module, ret);
  const MsTypeRef *written = target->func != NULL ? target->func->result : NULL;
  if (target->entry || (mir_ty_is_list(cx->module, ret, NULL) && written != NULL && !written->is_ref)) return false;
  const MsTy result = ms_ty_subst(&cx->program->types, ms_ty_result(&cx->program->types, target->ty), subst->vars, subst->args, subst->count);
  if (!hir_result_is_borrowed(cx->program, target->module, target->node) ||
      !(mir_needs_drop(cx->module, ret) || (result != MS_TY_NONE && ms_check_holds_resource(cx->program, result)))) return false;
  for (uint32_t i = 0; i < count; i++) if (params[i].mode == MM_MOVE) return false;
  const HirFunc *hfn = ms_hir_find_func(ms_hir_attach(cx->program), target->module, target->node);
  if (hfn == NULL) return false;
  for (size_t i = hfn->nparams; i < hfn->locals.len; i++) {
    if ((hfn->locals.ptr[i].flags & (HIR_LF_TEMP | HIR_LF_ALIAS)) != 0 || hfn->locals.ptr[i].ty == MS_TY_NONE) continue;
    const MsTy ct = ms_ty_subst(&cx->program->types, hfn->locals.ptr[i].ty, subst->vars, subst->args, subst->count);
    MsCloser inst;
    if (ct != MS_TY_NONE && hir_closer_of(cx->program, ct, &inst)) return false;
  }
  return hir_returns_places(cx, target->module, target->node, target->func, ms_ty_result(&cx->program->types, target->ty), 0,
                            rd->is_opt && mir_ty_opt_boxed(cx->module, rd->elem));
}

static bool target_keeps_ref(Lower *cx, const LowerTarget *target, const LowerSubst *subst, const MsTyParam *params, uint32_t count) {
  if (target->func == NULL || target->func->external || target->func->bodiless) return false;
  if (mir_ty_holds_ref(cx->module, lower_type(cx, subst, ms_ty_result(&cx->program->types, target->ty)))) return true;
  for (uint32_t i = 0; i < count; i++) {
    if ((params[i].flags & MS_PARAM_VAR) != 0 && mir_ty_holds_ref(cx->module, lower_type(cx, subst, params[i].ty))) return true;
  }
  return false;
}

static bool param_by_address(bool place, bool keeps, uint8_t flags) {
  return (flags & MS_PARAM_VAR) != 0 || (place && (flags & MS_PARAM_MOVE) == 0) || lower_held_by_address(keeps, flags);
}

static uint32_t reserve(Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs) {
  if (target->func != NULL && target->func->deferred) {
    const MsSpan name = ms_names_span(cx->program->names, target->name);
    char msg[160];
    (void)snprintf(msg, sizeof msg, "lowering reached `%.*s`, a standard body the checker never checked", (int)name.len, (const char *)name.ptr);
    ms_fatal(MS_FATAL_INVARIANT, msg);
  }
  MsTy vars[16];
  if (nargs > 16 || (nargs > 0 && !decl_variables(cx, target, vars, nargs))) return lower_fail_val(cx, "a function has too many type parameters");
  const LowerSubst subst = {vars, args, nargs};
  const MsTyTable *types = &cx->program->types;
  MsTyParam params[LOWER_MAX_PARAMS];
  const uint32_t count = target_params(cx, target, &subst, params);
  if (count != (target->receiver != MS_TY_NONE ? 1u : 0u) + (uint32_t)ms_ty_param_count(types, target->ty)) {
    const MsSpan file = cx->module->files.ptr[lower_file(cx, target->module)];
    (void)lower_user_fail(cx, "%.*s: a function takes at most %u parameters; pass a record instead", (int)file.len, (const char *)file.ptr, (unsigned)LOWER_MAX_PARAMS);
    return MIR_NONE;
  }
  MirParam *mp = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirParam, (size_t)count + 1);
  const bool keeps = target_keeps_ref(cx, target, &subst, params, count);
  for (uint32_t i = 0; i < count; i++) {
    /* A function that returns the address of a part takes every parameter it does not consume by address. The part
     * is inside a `hold` one, but the check that says so gives up on some bodies (a method of a type set that
     * returns another parameter, issue 8761), and those must keep an address to return. */
    const bool by_address = param_by_address(target->place, keeps, params[i].flags);
    mp[i] = (MirParam){by_address ? MIR_PTR : lower_type(cx, &subst, params[i].ty),
                       (uint8_t)((params[i].flags & MS_PARAM_MOVE) != 0 ? MM_MOVE : MM_BORROW)};
  }
  const MsTypeRef *wr = target->func != NULL ? target->func->result : NULL;
  const MirTy plain_ret = lower_type(cx, &subst, ms_ty_result(types, target->ty));
  const MirTy view_ret = wr != NULL && target->func->body.len != 0 && hir_written_ok_is_ref(cx->program, wr) &&
                         hir_result_is_borrowed(cx->program, target->module, target->node)
                         ? lower_result_view(cx, &subst, ms_ty_result(types, target->ty)) : plain_ret;
  const MirTy ret = target->place ? MIR_PTR : target->entry && view_ret == MIR_VOID ? MIR_INT : view_ret;
  MirFunc func;
  mir_func_init(cx->module, &func, instance_name(cx, target, args, nargs), mp, count, ret);
  func.display = lower_trace_name(cx, target->receiver, target->name);
  func.closer = target->receiver != MS_TY_NONE && (target->receiver_flags & MS_PARAM_MOVE) != 0 && lower_name_is(cx, target->name, "close");
  func.ret_borrowed = !target->place && view_ret == plain_ret && borrows_result(cx, target, &subst, ret, mp, count);
  if (func.ret_borrowed && lower_is_iface_or_opt(cx->module, ret)) { func.ret_borrowed = false; func.ret_view = true; }
  else if (!target->place && !func.ret_borrowed && hir_result_borrow_mask(cx->program, target->module, target->node) != 0) {
    /* A returned record/collection holding `&` views of `hold` arguments keeps those arguments alive in callers. */
    func.ret_view = true;
  }
  /* A resource result holds the callbacks moved into the call, so they may be closures into the caller's frame. */
  const bool holds = ms_check_holds_resource(cx->program, ms_ty_subst(&cx->program->types, ms_ty_result(types, target->ty), subst.vars, subst.args, subst.count));
  for (uint32_t i = 0; holds && i < count; i++) {
    func.keeps_scoped |= mp[i].mode == MM_MOVE && mir_ty_data(cx->module, mp[i].ty)->kind == MK_FN;
  }
  return mir_add_func(cx->module, &func);
}

uint32_t lower_instance(Lower *cx, const LowerTarget *target, const MsTy *args, uint32_t nargs, const LowerSubst *caller) {
  MsTy *concrete = MS_ARENA_NEW_ARRAY(&cx->program->arena, MsTy, (size_t)nargs + 1);
  for (uint32_t i = 0; i < nargs; i++) {
    concrete[i] = caller != NULL && caller->count > 0 && ms_ty_has_variable(&cx->program->types, args[i])
                  ? ms_ty_subst(&cx->program->types, args[i], caller->vars, caller->args, caller->count) : args[i];
  }
  MsStrBuild key = ms_strbuild_new();
  instance_key(cx, target, concrete, nargs, &key);
  const MsName id = ms_names_intern(&cx->instance_keys, ms_strbuild_span(&key));
  ms_strbuild_free(&key);
  if (id < cx->instances.len) return cx->instances.ptr[id].func;
  /* Reserve slot `id` before `reserve()` lowers parameter/return types, which may re-enter `lower_instance`
   * (for example, to lower a record's `drop` or `clone` hook) and push higher-indexed entries first. */
  lower_instance_list_push(&cx->instances, (LowerInstance){*target, concrete, nargs, MIR_NONE, true});
  const uint32_t func = reserve(cx, target, concrete, nargs);
  cx->instances.ptr[id] = (LowerInstance){*target, concrete, nargs, func, false};
  return func;
}

/* The reader of a function that returns an address: calls the place function with addresses and loads the part. */
static bool lower_reader(Lower *cx, const LowerInstance *instance, const MirFunc *stub) {
  LowerTarget place = instance->target;
  place.place = true;
  const uint32_t callee = lower_instance(cx, &place, instance->args, instance->nargs, NULL);
  if (callee == MIR_NONE || stub->nparams > LOWER_MAX_ARGS) return lower_fail(cx, "a reader could not be built");
  const MirFunc *real = &cx->module->funcs.ptr[callee];
  MirBuilder b;
  mir_b_init(&b, cx->module, stub->name, stub->params, stub->nparams, stub->ret);
  b.func.display = stub->display;
  b.func.ret_borrowed = stub->ret_borrowed;
  b.func.loc.file = MIR_NONE; /* an adapter with no source of its own: no frame in a fault trace */
  MirValue args[LOWER_MAX_ARGS];
  mir_b_params(&b, args, stub->nparams);
  MsTy vars[16];
  if (instance->nargs > 16 || (instance->nargs > 0 && !decl_variables(cx, &instance->target, vars, instance->nargs))) {
    lower_b_discard(&b);
    return lower_fail(cx, "a reader could not be built");
  }
  const LowerSubst subst = {vars, instance->args, instance->nargs};
  MsTyParam params[LOWER_MAX_PARAMS];
  const uint32_t pcount = target_params(cx, &instance->target, &subst, params);
  const bool keeps = target_keeps_ref(cx, &instance->target, &subst, params, pcount);
  for (uint32_t i = 0; i < stub->nparams; i++) {
    const uint8_t flags = i < pcount ? params[i].flags : 0;
    if (real->params[i].ty == MIR_PTR && !param_by_address(false, keeps, flags)) args[i] = mir_b_ptr_of(&b, args[i]);
  }
  const MirValue addr = mir_b_call(&b, callee, args, stub->nparams);
  mir_b_ret(&b, lower_place_read(cx, &b, addr, stub->ret, lower_target_place(cx, &instance->target) == HIR_PLACE_NULLABLE,
                                 stub->ret_borrowed));
  return lower_install_built(cx, instance->func, &b, true, MFK_NORMAL,
                             (MirLinkage)cx->module->funcs.ptr[instance->func].linkage) ||
         lower_fail(cx, "a reader could not be built");
}

static bool lower_body(Lower *cx, uint32_t index) {
  const LowerInstance instance = cx->instances.ptr[index];
  const LowerTarget *target = &instance.target;
  if (target->func == NULL) return lower_fail(cx, "a call reached a declaration with no body");
  MsTy vars[16];
  if (instance.nargs > 0 && !decl_variables(cx, target, vars, instance.nargs)) return false;
  const uint32_t file_id = lower_file(cx, target->module);
  MsPos moved_at = {0};
  MsName moved_name = 0;
  if (instance.nargs > 0 && hir_moves_instance(cx->program, target->module, target->node, target->func, vars, instance.args, instance.nargs, &moved_at, &moved_name)) {
    const MsSpan name = ms_names_span(cx->program->names, moved_name), file = cx->module->files.ptr[file_id];
    return lower_user_fail(cx, "%.*s:%u:%u: `%.*s` is moved here, but its parameter only borrows it, and a resource cannot be moved out of a borrow; declare the parameter `move`",
                           (int)file.len, (const char *)file.ptr, moved_at.line, moved_at.column, (int)name.len, (const char *)name.ptr);
  }
  const MirFunc stub = cx->module->funcs.ptr[instance.func];
  if (lower_target_place(cx, target) && !target->place && !lower_ty_is_view(cx->module, stub.ret)) {
    if (!lower_reader(cx, &instance, &stub)) return false;
    cx->instances.ptr[index].lowered = true;
    return true;
  }
  const LowerSubst hir_subst = {vars, instance.args, instance.nargs};
  if (lower_hir_try_body(cx, index, &stub, &hir_subst)) return true;
  if (cx->failed) return false;
  return lower_fail(cx, "a function could not be lowered from HIR");
}

bool lower_pending(Lower *cx) {
  for (bool progressed = true; progressed;) {
    progressed = false;
    for (size_t i = 0; i < cx->instances.len; i++) {
      if (cx->instances.ptr[i].lowered) continue;
      progressed = true;
      if (!lower_body(cx, (uint32_t)i) || cx->failed) {
        const MsSpan name = ms_names_span(cx->program->names, cx->instances.ptr[i].target.name);
        return lower_user_fail(cx, "  while lowering `%.*s`", (int)name.len, (const char *)name.ptr);
      }
    }
    if (!lower_default_bodies(cx, &progressed) || !lower_glue_bodies(cx, &progressed)) return false;
  }
  return true;
}

void lower_init(Lower *cx, MsCheckProgram *program, MirModule *module, MsStrBuild *error) {
  *cx = (Lower){.program = program, .module = module, .error = error, .unwinding = MIR_NONE};
  MsString probe = ms_string_empty();
  cx->copy_probe = ms_env_get("MS_COPY_PROBE", &probe) && ms_string_span(&probe).len != 0;
  ms_string_release(&probe);
  ms_names_init(&cx->instance_keys);
  ms_names_init(&cx->vtable_keys);
  (void)ms_names_intern(&cx->vtable_keys, ms_span_of_text(""));
  mir_idlist_push(&cx->vtables, MIR_NONE);
  (void)ms_names_intern(&cx->instance_keys, ms_span_of_text(""));
  lower_instance_list_push(&cx->instances, (LowerInstance){{0}, NULL, 0, MIR_NONE, true});
}

void lower_release(Lower *cx) {
  lower_ty_map_free(&cx->types); lower_ty_map_free(&cx->views);
  ms_names_free(&cx->instance_keys); ms_names_free(&cx->vtable_keys);
  mir_idlist_free(&cx->vtables); mir_idlist_free(&cx->hooked); mir_idlist_free(&cx->files);
  lower_instance_list_free(&cx->instances);
  lower_default_list_free(&cx->defaults); lower_glue_list_free(&cx->glues); lower_source_list_free(&cx->sources);
}

enum { ENTRY_OK_CASE = 0, ENTRY_ERROR_CASE = 1, ENTRY_MESSAGE_FIELD = 0 };

uint32_t lower_entry_status(Lower *cx, uint32_t main_func) {
  const MirFunc *main = &cx->module->funcs.ptr[main_func];
  uint32_t alt = 0;
  const bool is_result = main->ret != MIR_VOID && lower_result_def(cx->module, main->ret, &alt);
  if (main->nparams != 0 || (main->ret != MIR_VOID && !is_result)) return main_func;
  /* Keep user `main` out of the synthetic `main.entry` wrapper so fault traces report `main`, not `main.entry`. */
  cx->module->funcs.ptr[main_func].inline_hint = MINL_NEVER;
  MirBuilder b;
  mir_b_init(&b, cx->module, mir_name(cx->module, ms_span_of_text("main.entry")), NULL, 0, MIR_INT);
  const MirValue result = mir_b_call(&b, main_func, NULL, 0);
  if (is_result) {
    const MirAltDef *def = &cx->module->alts.ptr[alt];
    const MirBlock fail = mir_b_new_block(&b), done = mir_b_new_block(&b);
    mir_b_cond_seal(&b, mir_b_icmp(&b, MCC_NE, mir_b_alt_tag(&b, result), mir_b_iconst(&b, ENTRY_OK_CASE)), fail, done);
    mir_b_switch_to(&b, fail);
    const MirTy ety = def->cases[ENTRY_ERROR_CASE].fields[0].ty;
    const MirValue msg = mir_b_type_get(&b, mir_b_alt_get(&b, result, alt, ENTRY_ERROR_CASE, 0, ety), mir_ty_data(cx->module, ety)->id, ENTRY_MESSAGE_FIELD, MIR_STR);
    const uint32_t wr = lower_rt_extern(cx, "msrt_io_write_stderr", &(const MirParam){MIR_STR, (uint8_t)MM_BORROW}, 1, MIR_VOID, false);
    (void)mir_b_call_rt1(&b, wr, mir_b_str_cstr(&b, "error: "));
    (void)mir_b_call_rt1(&b, wr, msg);
    (void)mir_b_call_rt1(&b, wr, mir_b_str_cstr(&b, "\n"));
    mir_b_drop(&b, result);
    mir_b_ret(&b, mir_b_iconst(&b, 1));
    mir_b_switch_to(&b, done);
    const MirTy ok_ty = def->cases[ENTRY_OK_CASE].nfields == 0 ? MIR_VOID : def->cases[ENTRY_OK_CASE].fields[0].ty;
    const MirTyData *od = mir_ty_data(cx->module, ok_ty);
    MirValue status = mir_b_iconst(&b, 0);
    if (ok_ty == MIR_INT) status = mir_b_alt_get(&b, result, alt, ENTRY_OK_CASE, 0, ok_ty);
    else if (od->is_opt && od->elem == MIR_INT) {
      const MirValue v = mir_b_alt_get(&b, result, alt, ENTRY_OK_CASE, 0, ok_ty);
      status = mir_b_select(&b, mir_b_opt_is_some(&b, v), mir_b_opt_get(&b, v, MIR_INT), status);
    }
    mir_b_drop(&b, result);
    mir_b_ret(&b, status);
  } else mir_b_ret(&b, mir_b_iconst(&b, 0));
  const uint32_t id = lower_b_finish(&b);
  if (id == MIR_NONE) (void)lower_fail(cx, "the entry function could not be built");
  return id;
}

bool ms_lower_program(MsCheckProgram *program, uint32_t entry_module, MirModule *module, MsStrBuild *error) {
  Lower cx;
  lower_init(&cx, program, module, error);
  MsName main_name = MS_NAME_EMPTY;
  const MsSymbolId *found = ms_names_find(program->names, ms_span_of_text("main"), &main_name)
                            ? ms_scope_get(&program->modules.ptr[entry_module].scope, main_name) : NULL;
  bool ok = found != NULL || lower_user_fail(&cx, "the entry file has no `main` function; declare `fn main()`");
  if (ok) {
    MsSpan stem = ms_names_span(program->names, program->modules.ptr[entry_module].file);
    for (size_t at = stem.len; at > 0; at--) if (stem.ptr[at - 1] == '/' || stem.ptr[at - 1] == '\\') { stem = (MsSpan){stem.ptr + at, stem.len - at}; break; }
    if (stem.len > 3 && ms_span_is_text((MsSpan){stem.ptr + stem.len - 3, 3}, ".ms")) stem.len -= 3;
    module->name = mir_name(module, stem);
    LowerTarget target = lower_symbol_target(&cx, *found);
    const uint32_t entry = lower_instance(&cx, &target, NULL, 0, NULL);
    ok = entry != MIR_NONE && lower_pending(&cx);
    const uint32_t start = ok ? lower_entry_status(&cx, entry) : entry;
    ok = ok && start != MIR_NONE;
    module->entry = start;
    if (start != MIR_NONE) module->funcs.ptr[start].linkage = ML_EXPORT;
  }
  lower_release(&cx);
  return ok && !cx.failed;
}
