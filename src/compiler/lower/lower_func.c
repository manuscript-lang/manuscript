/* compiler/lower/lower_func.c: lowering driver, instance reservation, shared/narrowed body prescan, and main.entry. */
#include <stdio.h>
#include "base/env.h"
#include "base/fatal.h"
#include "compiler/lower/lower_internal.h"
#include "compiler/syntax/walk.h"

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

typedef struct PlaceReturns {
  Lower *cx;
  const MsFacts *facts;
  const MsFunc *func;
  MsTy result;
  uint32_t depth, returns, places;
  bool boxed;
} PlaceReturns;

static bool returns_places(Lower *cx, uint32_t module, const MsFunc *func, MsTy result, uint32_t depth, bool boxed);

/* Checks if a call result borrows from a freshly built argument (kind != NONE -> false when any borrowing arg is built) or returns an element. */
static bool call_source_check(const PlaceReturns *c, const MsCall *call, const MsExpr *value, bool check_built) {
  const MsTyTable *types = &c->cx->program->types;
  const MsTy res = ms_facts_type(c->facts, value->id);
  for (uint32_t i = 0; i < call->arg_count; i++) {
    if (call->args[i].node.node == 0) continue;
    const MsFacts *af = &c->cx->program->modules.ptr[call->args[i].node.module].facts;
    if (check_built && af != c->facts) continue;
    const MsTy arg = ms_facts_type(af, call->args[i].node.node);
    bool match = false;
    for (size_t a = 0; arg != MS_TY_NONE && a < ms_ty_arg_count(types, arg); a++) match |= ms_ty_args(types, arg)[a] == res;
    if (!check_built) { if (match) return true; continue; }
    if (!((arg == res && i > 0) || match)) continue;
    const MsExpr *w = fn_written_arg(value, call->args[i].node.node);
    if (w != NULL && w->kind != MS_E_NAME && w->kind != MS_E_MEMBER && w->kind != MS_E_INDEX && w->kind != MS_E_APPLY) return true;
  }
  return false;
}

static bool native_returns_element(const PlaceReturns *c, const MsCall *call, const MsExpr *v) {
  return !call_source_check(c, call, v, true) && call_source_check(c, call, v, false);
}

/* A parameter taken by value could be the very value the callee returns, so it ends the borrow. A plain scalar (an
 * index, a count) owns nothing a result could borrow, so `self.items.get(index)` still returns a borrow. */
static bool takes_owned_param(const MsTyTable *types, MsTy at_call, const MsFunc *callee) {
  if (at_call == MS_TY_NONE || ms_ty_kind(types, at_call) != MS_TY_FUNCTION || ms_ty_param_count(types, at_call) != callee->params.len) return true;
  for (uint32_t i = 0; i < callee->params.len; i++) {
    if (callee->params.ptr[i]->moving && !ms_ty_is_plain_scalar(types, ms_ty_params(types, at_call)[i].ty)) return true;
  }
  return false;
}

static bool call_borrows(const PlaceReturns *c, const MsExpr *value) {
  const MsCall *call = ms_facts_call(c->facts, value->id);
  if (call == NULL) return false;
  if (call->callee.kind == MS_REF_NATIVE) {
    return ms_own_declared_ref_result(c->cx->program, &call->callee) || native_returns_element(c, call, value);
  }
  const MsTyTable *types = &c->cx->program->types;
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) {
    return call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION &&
           ms_ty_result_ref(types, call->callee_ty) && !call_source_check(c, call, value, true);
  }
  if (c->depth >= 4) return false;
  const MsFunc *callee = ms_own_find_func(c->cx->program, &call->callee);
  if (callee == c->func) return true;
  if (callee != NULL && (callee->bodiless || callee->external)) {
    return ms_own_declared_ref_result(c->cx->program, &call->callee) || native_returns_element(c, call, value);
  }
  if (callee == NULL || !ms_own_result_is_borrowed(c->cx->program, call->callee.decl.module, call->callee.decl.node) ||
      (call->callee.kind == MS_REF_METHOD && ms_method_of_func(callee)->consuming)) return false;
  const MsTy sig = ms_facts_type(&c->cx->program->modules.ptr[call->callee.decl.module].facts, call->callee.decl.node);
  if (takes_owned_param(types, call->callee_ty, callee)) return false;
  const MsTy res = sig != MS_TY_NONE && ms_ty_kind(types, sig) == MS_TY_FUNCTION ? ms_ty_result(types, sig) : MS_TY_NONE;
  return !call_source_check(c, call, value, true) && returns_places(c->cx, call->callee.decl.module, callee, res, c->depth + 1, c->boxed);
}

static bool returns_a_place(const PlaceReturns *c, const MsExpr *value) {
  if (value->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(c->facts, value->id);
    return ref != NULL && (ref->kind == MS_REF_PARAM || ref->kind == MS_REF_LOCAL);
  }
  if (value->kind == MS_E_CALL) return call_borrows(c, value);
  if (value->kind == MS_E_BINARY && value->op == MS_B_OR &&
      ms_ty_is(&c->cx->program->types, ms_facts_type(c->facts, value->u.bin.left->id), MS_BUILTIN_Nullable)) {
    const MsExpr *left = value->u.bin.left;
    const bool held = left->kind == MS_E_CALL && ms_own_native_get(c->cx->program, c->facts, left) != MS_NATIVE_GET_NONE;
    return (held || returns_a_place(c, left)) && returns_a_place(c, value->u.bin.right);
  }
  return value->kind == MS_E_MEMBER || value->kind == MS_E_INDEX || value->kind == MS_E_APPLY;
}

/* One returned value (see `ms_each_returned`). */
static void count_place_value(void *ctx, const MsExpr *v) {
  PlaceReturns *c = ctx;
  if (v->kind == MS_E_NAME && ms_span_is_text(ms_names_span(c->cx->program->names, v->u.sym), "null")) {
    const MsRef *ref = ms_facts_ref(c->facts, v->id);
    if (ref == NULL || (ref->kind != MS_REF_PARAM && ref->kind != MS_REF_LOCAL)) return;
  }
  c->returns++;
  if (c->result != MS_TY_NONE && ms_facts_type(c->facts, v->id) != c->result) {
    const MsConversion *conv = ms_facts_conversion(c->facts, v->id);
    if (conv == NULL || (conv->kind != MS_CONV_OPTIONAL_WRAP && conv->kind != MS_CONV_INTERFACE_VIEW && conv->kind != MS_CONV_NARROW)) return;
    MsExpr *ctr = NULL, *key = NULL;
    if (c->boxed && conv->kind == MS_CONV_OPTIONAL_WRAP &&
        !(ms_expr_index(v, &ctr, &key) && ms_ty_is(&c->cx->program->types, ms_facts_type(c->facts, ctr->id), MS_BUILTIN_List))) return;
    if (conv->kind == MS_CONV_INTERFACE_VIEW) {
      const LowerSubst none = {0};
      if (ms_ty_has_variable(&c->cx->program->types, conv->from) || !mir_needs_drop(c->cx->module, lower_type(c->cx, &none, conv->from))) return;
    }
  }
  c->places += returns_a_place(c, v) ? 1u : 0u;
}

static void count_place_returns(void *ctx, const MsStmt *stmt) {
  if (stmt->kind == MS_S_RETURN) ms_each_returned(stmt->u.expr, count_place_value, ctx);
}

static bool returns_places(Lower *cx, uint32_t module, const MsFunc *func, MsTy result, uint32_t depth, bool boxed) {
  PlaceReturns counts = {cx, &cx->program->modules.ptr[module].facts, func, result, depth, 0, 0, boxed};
  ms_walk_block(&(const MsVisitor){.ctx = &counts, .stmt = count_place_returns}, func->body);
  return counts.returns != 0 && counts.returns == counts.places;
}

typedef struct BodyCloses { const Lower *cx; const MsFacts *facts; const LowerSubst *subst; bool found; } BodyCloses;

static void note_body_closes(void *ctx, const MsStmt *stmt) {
  BodyCloses *cl = ctx;
  const MsCloser *closer = stmt->kind == MS_S_BIND ? ms_facts_closer(cl->facts, stmt->u.bind.pattern->id) : NULL;
  if (closer == NULL || (closer->flags & MS_CLOSER_DROP) != 0 || cl->found) return;
  MsCloser inst;
  if ((closer->flags & MS_CLOSER_GENERIC) != 0) {
    const MsTy bound = ms_facts_type(cl->facts, stmt->u.bind.pattern->id);
    const MsTy concrete = bound == MS_TY_NONE ? bound : ms_ty_subst((MsTyTable *)&cl->cx->program->types, bound, cl->subst->vars, cl->subst->args, cl->subst->count);
    if (concrete != MS_TY_NONE && !ms_own_closer_of(cl->cx->program, concrete, &inst)) return;
  }
  cl->found = true;
}

static bool borrows_result(Lower *cx, const LowerTarget *target, const LowerSubst *subst, MirTy ret, const MirParam *params, uint32_t count) {
  const MirTyData *rd = mir_ty_data(cx->module, ret);
  const MsTypeRef *written = target->func != NULL ? target->func->result : NULL;
  if (target->entry || (rd->kind == MK_LIST && written != NULL && !written->is_ref)) return false;
  BodyCloses cl = {cx, &cx->program->modules.ptr[target->module].facts, subst, false};
  ms_walk_block(&(const MsVisitor){.ctx = &cl, .stmt = note_body_closes}, target->func->body);
  const MsTy result = ms_ty_subst(&cx->program->types, ms_ty_result(&cx->program->types, target->ty), subst->vars, subst->args, subst->count);
  if (cl.found || !ms_own_result_is_borrowed(cx->program, target->module, target->node) ||
      !(mir_needs_drop(cx->module, ret) || (result != MS_TY_NONE && ms_check_holds_resource(cx->program, result)))) return false;
  for (uint32_t i = 0; i < count; i++) if (params[i].mode == MM_MOVE) return false;
  return returns_places(cx, target->module, target->func, ms_ty_result(&cx->program->types, target->ty), 0,
                        rd->is_opt && mir_ty_opt_boxed(cx->module, rd->elem));
}

/* Whether a unit build gives `target` to its module's unit: source code that takes no type argument. */
static bool is_unit_function(const Lower *cx, const LowerTarget *target, uint32_t nargs) {
  return cx->per_file && nargs == 0 && target->nvariables == 0 && target->outer.len == 0 && !target->entry && !(lower_target_place(cx, target) && !target->place) &&
         (target->func == NULL || (target->func->type_params.len == 0 && !target->func->external && !target->func->bodiless));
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
  const bool bodied = target->func != NULL && !target->func->external && !target->func->bodiless;
  bool keeps = bodied && mir_ty_holds_ref(cx->module, lower_type(cx, &subst, ms_ty_result(types, target->ty)));
  for (uint32_t i = 0; bodied && !keeps && i < count; i++) {
    keeps = (params[i].flags & MS_PARAM_VAR) != 0 && mir_ty_holds_ref(cx->module, lower_type(cx, &subst, params[i].ty));
  }
  for (uint32_t i = 0; i < count; i++) {
    /* A function that returns the address of a part takes every parameter it does not consume by address. The part
     * is inside a `hold` one, but the check that says so gives up on some bodies (a method of a type set that
     * returns another parameter, issue 8761), and those must keep an address to return. */
    const bool by_address = (params[i].flags & MS_PARAM_VAR) != 0 || (target->place && (params[i].flags & MS_PARAM_MOVE) == 0) ||
                            lower_held_by_address(keeps, params[i].flags);
    mp[i] = (MirParam){by_address ? MIR_PTR : lower_type(cx, &subst, params[i].ty),
                       (uint8_t)((params[i].flags & MS_PARAM_MOVE) != 0 ? MM_MOVE : MM_BORROW)};
  }
  const MsTypeRef *wr = target->func != NULL ? target->func->result : NULL;
  const MirTy plain_ret = lower_type(cx, &subst, ms_ty_result(types, target->ty));
  const MirTy view_ret = wr != NULL && target->func->body.len != 0 && ms_own_written_ok_is_ref(cx->program, wr) &&
                         ms_own_result_is_borrowed(cx->program, target->module, target->node)
                         ? lower_result_view(cx, &subst, ms_ty_result(types, target->ty)) : plain_ret;
  const MirTy ret = target->place ? MIR_PTR : target->entry && view_ret == MIR_VOID ? MIR_INT : view_ret;
  const bool ext_user = is_unit_function(cx, target, nargs);
  MirFunc func;
  mir_func_init(cx->module, &func, ext_user ? lower_ext_func_name(cx, target) : instance_name(cx, target, args, nargs), mp, count, ret);
  func.display = lower_trace_name(cx, target->receiver, target->name);
  func.closer = target->receiver != MS_TY_NONE && (target->receiver_flags & MS_PARAM_MOVE) != 0 && lower_name_is(cx, target->name, "close");
  func.ret_borrowed = !target->place && view_ret == plain_ret && borrows_result(cx, target, &subst, ret, mp, count);
  if (func.ret_borrowed && lower_is_iface_or_opt(cx->module, ret)) { func.ret_borrowed = false; func.ret_view = true; }
  else if (!target->place && !func.ret_borrowed && ms_own_result_borrow_mask(cx->program, target->module, target->node) != 0) {
    /* A returned record/collection holding `&` views of `hold` arguments keeps those arguments alive in callers. */
    func.ret_view = true;
  }
  if (ext_user) {
    func.loc = (MirLoc){lower_file(cx, target->module), 0, 0, 0};
    if (target->module == cx->only_module) func.linkage = ML_EXPORT;
    else {
      func.linkage = ML_IMPORT;
      ms_lower_need_list_push(cx->needs, (MsLowerNeed){target->module, target->node, (uint32_t)cx->module->funcs.len});
      mir_block_list_free(&func.blocks);
      if (ret != MIR_VOID && mir_needs_drop(cx->module, ret)) func.ret_view = true;
    }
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
  const bool imported = is_unit_function(cx, target, nargs) && target->module != cx->only_module;
  cx->instances.ptr[id] = (LowerInstance){*target, concrete, nargs, func, imported};
  return func;
}

/* ---- single-pass prescan (`fn_find_shared`) & shared body setup/finish ---- */

typedef struct BodyScan { LowerFn *fn; const MsExpr *callee, *applied; bool stored, spread; } BodyScan;

static void mark_changed(LowerFn *fn, const MsExpr *place) {
  const MsRef *ref = fn_name_fact(fn, place != NULL ? fn_place_root(place, true, false) : NULL);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) fn->holds_value[ref->local] |= LF_CHANGED;
}

/* The local `place` is rooted at is stored as a borrow: it lives in a cell, or names a part by its address. */
static bool mark_borrow_stored(LowerFn *fn, const MsExpr *place) {
  const MsExpr *root = fn_place_root(place, true, false);
  const MsRef *ref = root != NULL ? fn_name_fact(fn, root) : NULL;
  if (ref != NULL && ref->kind == MS_REF_PARAM) fn_share_owner(fn, root);
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->local >= fn->nvars || (fn->holds_value[ref->local] & LF_BORROW_STORED) != 0) return false;
  fn->holds_value[ref->local] |= LF_BORROW_STORED;
  fn_share_owner(fn, root);
  return true;
}

static bool local_borrow_stored(const LowerFn *fn, const MsRef *ref, uint32_t offset) {
  return ref != NULL && (ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_CASE || ref->kind == MS_REF_TYPE) && fn_borrow_stored(fn, ref->local + offset);
}

/* A name bound to a part of another local, and stored as a borrow, borrows that local in turn: a plain binding,
 * a loop's item, or the binding of an `if`. */
static void spread_borrow_stored(void *ctx, const MsStmt *stmt) {
  BodyScan *scan = ctx;
  LowerFn *fn = scan->fn;
  const MsExpr *from = NULL;
  if (stmt->kind == MS_S_BIND && stmt->u.bind.pattern->kind == MS_P_NAME && stmt->u.bind.value != NULL &&
      local_borrow_stored(fn, ms_facts_ref(fn->facts, stmt->u.bind.pattern->id), 0) && ms_facts_use(fn->facts, stmt->u.bind.value->id) != MS_USE_MOVE) {
    from = stmt->u.bind.value;
  } else if (stmt->kind == MS_S_FOR && local_borrow_stored(fn, ms_facts_ref(fn->facts, stmt->id), 0)) {
    from = stmt->u.each.iter;
  } else if (stmt->kind == MS_S_IF && stmt->u.branch.binding != NULL && stmt->u.branch.binding->kind == MS_P_NAME &&
             local_borrow_stored(fn, ms_facts_ref(fn->facts, stmt->u.branch.binding->id), 0)) {
    from = stmt->u.branch.cond;
  }
  if (from != NULL && mark_borrow_stored(fn, from)) scan->spread = true;
}

/* The same for what a `match` arm binds out of its subject. */
static void spread_borrow_stored_arms(void *ctx, const MsExpr *expr) {
  BodyScan *scan = ctx;
  LowerFn *fn = scan->fn;
  for (uint32_t arm = 0; expr->kind == MS_E_MATCH && arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    const MsRef *ref = ms_facts_ref(fn->facts, one->id);
    for (uint32_t at = 0; at < one->bindings.len; at++) {
      if (local_borrow_stored(fn, ref, at) && mark_borrow_stored(fn, expr->u.match.scrutinee)) scan->spread = true;
    }
  }
}

/* A `var` bound to a place call and changed in place aliases the part, so the owners it is held from need addresses. */
static void share_place_binds(void *ctx, const MsStmt *stmt) {
  LowerFn *fn = ctx;
  const MsRef *ref = stmt->kind == MS_S_BIND && stmt->u.bind.is_mutable && stmt->u.bind.pattern->kind == MS_P_NAME ? ms_facts_ref(fn->facts, stmt->u.bind.pattern->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && (fn->holds_value[ref->local] & LF_CHANGED) != 0) fn_share_place_owners(fn, stmt->u.bind.value);
  if (fn_borrows_var_field(fn, stmt)) fn_share_owner(fn, fn_member_root(stmt->u.bind.value));
}

static void body_scan_stmt(void *ctx, const MsStmt *stmt) {
  LowerFn *fn = ((BodyScan *)ctx)->fn;
  if (stmt->kind != MS_S_ASSIGN) return;
  if (stmt->u.assign.member_target) {
    const MsRef *ref = fn_name_fact(fn, stmt->u.assign.target != NULL ? fn_member_root(stmt->u.assign.target) : NULL);
    if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 64) fn->param_writes |= UINT64_C(1) << ref->local;
    mark_changed(fn, stmt->u.assign.target);
    return;
  }
  const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.assign.target != NULL ? stmt->u.assign.target->id : stmt->id);
  if (ref == NULL || ref->kind != MS_REF_LOCAL || ref->local >= fn->nvars) return;
  const uint32_t l = ref->local;
  const MsPos prev = fn->var_last_store[l];
  if (stmt->pos.line > prev.line || (stmt->pos.line == prev.line && stmt->pos.column > prev.column)) fn->var_last_store[l] = stmt->pos;
  if ((fn->holds_value[l] & LF_STORES_OWNED) == 0) {
    const MsExpr *st = stmt->u.assign.value;
    const MsCall *cal = st != NULL && st->kind == MS_E_CALL && !stmt->u.assign.has_compound ? ms_facts_call(fn->facts, st->id) : NULL;
    if (cal == NULL || (cal->callee.kind != MS_REF_FUNCTION && cal->callee.kind != MS_REF_METHOD) ||
        !ms_own_result_is_borrowed(fn->cx->program, cal->callee.decl.module, cal->callee.decl.node)) {
      fn->holds_value[l] |= LF_STORES_OWNED;
    }
  }
}

static void find_shared_method(BodyScan *scan, const MsExpr *expr) {
  LowerFn *fn = scan->fn;
  const MsRef *ref = ms_facts_ref(fn->facts, expr->id), *place = fn_name_fact(fn, expr->u.member.left);
  const bool local = place != NULL && place->kind == MS_REF_LOCAL && place->local < fn->nvars;
  const bool param = place != NULL && place->kind == MS_REF_PARAM && place->local < 32;
  if (ref == NULL || (ref->kind != MS_REF_METHOD && ref->kind != MS_REF_NATIVE) || (!local && !param)) return;
  LowerTarget target;
  bool changes = false;
  if (ref->kind == MS_REF_METHOD && fn_callee_target(fn, &(const MsCall){.callee = *ref}, &target)) {
    changes = (target.receiver_flags & MS_PARAM_VAR) != 0;
  } else {
    const MsExpr *typed = scan->applied != NULL && scan->applied->u.apply.left == expr ? scan->applied : expr;
    const MirTyData *data = fn_ty_data(fn, fn_node_ty(fn, typed->id));
    changes = data->kind == MK_FN && fn_native_changes_receiver(fn, fn_node_checked(fn, expr->u.member.left->id), ms_names_span(fn->cx->program->names, expr->u.member.name));
  }
  if (!changes) return;
  mark_changed(fn, expr->u.member.left);
  if (local) fn->shared[place->local] = LOWER_SHARED;
  else fn->shared_params |= 1u << place->local;
}

static void body_scan_expr(void *ctx, const MsExpr *expr) {
  BodyScan *scan = ctx;
  LowerFn *fn = scan->fn;
  if (ms_facts_conversion_of(fn->facts, expr->id, MS_CONV_REF) != NULL && mark_borrow_stored(fn, expr)) scan->stored = true;
  if (expr->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(fn->facts, expr->id);
    if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && (fn->holds_value[ref->local] & LF_NARROWED) == 0) {
      const MsConversion *list = fn->facts->conversions.ptr, *last = ms_facts_conversion(fn->facts, expr->id);
      for (size_t idx = last != NULL ? (size_t)(last - list) + 1 : 0; idx-- > 0 && list[idx].node == expr->id;) {
        if (list[idx].kind == MS_CONV_NARROW) { fn->holds_value[ref->local] |= LF_NARROWED; break; }
      }
    }
  } else if (expr->kind == MS_E_CALL) {
    scan->callee = expr->u.call.callee;
    const MsCall *call = ms_facts_call(fn->facts, expr->id);
    for (uint32_t at = 0; call != NULL && at < call->arg_count; at++) {
      /* An argument the callee takes by address so that something can keep borrows of it is stored as a borrow. */
      const MsExpr *held = call->args[at].source == MS_ARG_WRITTEN && fn_held_by_address(fn, expr, call, at) ? fn_written_arg(expr, call->args[at].node.node) : NULL;
      if (held != NULL && mark_borrow_stored(fn, held)) scan->stored = true;
      const MsExpr *w = (call->args[at].flags & MS_PARAM_VAR) != 0 && call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
      const MsExpr *root = w != NULL ? fn_member_root(w) : NULL;
      mark_changed(fn, w);
      const MsRef *ref = root != NULL && root != w ? fn_name_fact(fn, root) : NULL;
      if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 64) fn->param_writes |= UINT64_C(1) << ref->local;
    }
  } else if (expr->kind == MS_E_APPLY && expr->u.apply.types.len != 0) {
    scan->applied = expr;
  } else if (expr->kind == MS_E_MEMBER) {
    if (ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE) {
      const MsRef *ref = fn_name_fact(fn, fn_member_root(expr));
      if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) fn->holds_value[ref->local] |= LF_HOLDS_VALUE;
      if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 64) {
        fn->param_writes |= UINT64_C(1) << ref->local;
        fn->param_moves |= UINT64_C(1) << ref->local;
      }
    }
    if (expr != scan->callee) find_shared_method(scan, expr);
  } else if (expr->kind == MS_E_LAMBDA && !fn->failed) {
    fn_lambda_mark_shared(fn, expr);
  }
}

void fn_find_shared(LowerFn *fn, MsStmts body) {
  fn->shared = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint8_t, (size_t)fn->nvars + 1);
  fn->holds_value = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint8_t, (size_t)fn->nvars + 1);
  fn->var_last_store = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MsPos, (size_t)fn->nvars + 1);
  fn->param_writes = fn->param_moves = 0;
  BodyScan scan = {.fn = fn};
  ms_walk_block(&(const MsVisitor){.ctx = &scan, .stmt = body_scan_stmt, .expr = body_scan_expr}, body);
  for (scan.spread = scan.stored; scan.spread;) {
    scan.spread = false;
    ms_walk_block(&(const MsVisitor){.ctx = &scan, .stmt = spread_borrow_stored, .expr = spread_borrow_stored_arms}, body);
  }
  ms_walk_block(&(const MsVisitor){.ctx = fn, .stmt = share_place_binds}, body);
}

void fn_bind_move_param(LowerFn *fn, uint32_t index, MsTy checked, MirValue value, MirVar *var_out, bool drop_record, bool has_write, bool has_move) {
  const MirTy ty = fn_val_ty(fn, value);
  const bool drops = fn_drops(fn, ty);
  if (has_write && !has_move && drop_record && index < LOWER_MAX_CLOSING_PARAMS &&
      !(checked != MS_TY_NONE && ms_own_closer_of(fn->cx->program, fn_subst(fn, checked), &(MsCloser){0}))) {
    *var_out = mir_b_declare_var(&fn->b, ty, MM_BORROW);
    if (fn_own_param(fn, index, checked, value, *var_out, false)) {
      fn->closing_var[fn->nvars + index] = true;
      fn->closing_types[fn->nvars + index] = ty;
    }
    return;
  }
  *var_out = mir_b_declare_var(&fn->b, ty, MM_MOVE);
  mir_b_def_var(&fn->b, *var_out, value);
  if (has_write || (checked != MS_TY_NONE && fn_owns_fields(fn, ty, checked) && !drop_record)) (void)fn_scope_own_var(fn, *var_out, checked);
  else if (drops) fn_own(fn, fn_scope(fn), value);
}

void fn_finish_body(LowerFn *fn, bool unit_result) {
  if (fn->terminated) return;
  uint32_t alt = 0;
  bool reachable = false;
  if (lower_result_def(fn->cx->module, fn->ret, &alt)) {
    const MirCaseDef *ok = &fn->cx->module->alts.ptr[alt].cases[0];
    reachable = ok->nfields == 0 || ok->fields[0].ty == MIR_VOID;
  } else {
    reachable = fn->ret == MIR_VOID || fn->decl_void || fn_ty_data(fn, fn->ret)->is_opt;
  }
  if (!reachable) { mir_b_unreachable(&fn->b); return; }
  MirValue done = MIR_NONE;
  if (!unit_result && (done = fn_result_wrap(fn, MIR_NONE)) == MIR_NONE) done = fn_default_result(fn);
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, done);
}

static void bind_params(LowerFn *fn, const LowerTarget *target) {
  MsTyParam params[LOWER_MAX_PARAMS];
  const uint32_t count = target_params(fn->cx, target, &fn->subst, params), offset = target->receiver != MS_TY_NONE ? 1 : 0;
  MirValue *values = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, (size_t)count + 1);
  mir_b_params(&fn->b, values, count);
  fn->param_vars = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirVar, (size_t)count + 1);
  for (uint32_t i = 0; i < count; i++) {
    const MirTy ty = fn_val_ty(fn, values[i]);
    /* Held by address: for an address result, or for a result that keeps borrows of it (`lower_held_by_address`). */
    const bool held_place = (params[i].flags & (MS_PARAM_MOVE | MS_PARAM_VAR)) == 0 && (fn->place || (ty == MIR_PTR && fn_type(fn, params[i].ty) != MIR_PTR));
    if ((params[i].flags & MS_PARAM_VAR) != 0 || held_place) {
      if (i < LOWER_MAX_CLOSING_PARAMS && (held_place || (fn->shared_params >> i & 1u) != 0 || fn_ty_data(fn, fn_type(fn, params[i].ty))->kind == MK_TYPE)) {
        const MirTy slot_ty = fn_type(fn, params[i].ty);
        fn->param_vars[i] = mir_b_declare_var(&fn->b, slot_ty, MM_BORROW);
        fn->closing[fn->nvars + i] = values[i];
        fn->closing_var[fn->nvars + i] = true;
        fn->closing_types[fn->nvars + i] = slot_ty;
      } else fn_bind_var_param(fn, &fn->param_vars[i], values[i], fn_type(fn, params[i].ty));
      continue;
    }
    MsName pname = i < offset ? mir_name(fn->cx->module, ms_span_of_text("self"))
                 : i - offset < target->func->params.len ? mir_name(fn->cx->module, ms_names_span(fn->cx->program->names, target->func->params.ptr[i - offset]->name)) : MS_NAME_EMPTY;
    if (pname != MS_NAME_EMPTY) mir_named_value_list_push(&mir_b_func(&fn->b)->names, (MirNamedValue){values[i], pname, true, 0});
    if ((params[i].flags & MS_PARAM_MOVE) == 0) {
      fn->param_vars[i] = mir_b_declare_var(&fn->b, ty, MM_BORROW);
      mir_b_def_var(&fn->b, fn->param_vars[i], values[i]);
      continue;
    }
    const bool recv = offset == 1 && i == 0;
    if (recv && ms_span_is_text(ms_names_span(fn->cx->program->names, target->func->name), ms_hook_name(MS_HOOK_DROP)) && ms_check_drops(fn->cx->program, target->receiver)) {
      /* Inside its own `drop` the value is already at the end of its life: the body changes it in place and nothing runs `drop` on it again. */
      fn_bind_var_param(fn, &fn->param_vars[i], mir_b_slot_with(&fn->b, ty, values[i], false), ty);
      mir_b_forget(&fn->b, values[i]);
      continue;
    }
    const MsParam *decl = !recv && i >= offset && i - offset < target->func->params.len ? target->func->params.ptr[i - offset] : NULL;
    const MsNode site = recv ? target->node : (decl == NULL ? 0 : decl->id);
    const MsCloser *closer = site == 0 ? NULL : ms_facts_closer(fn->facts, site);
    const MsTy checked = recv ? target->receiver : (decl == NULL ? MS_TY_NONE : ms_facts_type(fn->facts, decl->id));
    if (fn_closer_for(fn, closer, checked, true)) {
      fn->param_vars[i] = mir_b_declare_var(&fn->b, ty, MM_BORROW);
      (void)fn_own_param(fn, i, checked, values[i], fn->param_vars[i], closer != NULL && (closer->flags & MS_CLOSER_FIELDS) != 0);
      continue;
    }
    const bool drop_rec = fn_drops(fn, ty) && fn_ty_data(fn, ty)->kind == MK_TYPE;
    const bool has_w = i < 64 && (fn->param_writes >> i & UINT64_C(1)) != 0;
    const bool has_m = i < 64 && (fn->param_moves >> i & UINT64_C(1)) != 0;
    fn_bind_move_param(fn, i, closer != NULL ? checked : (has_w ? checked : MS_TY_NONE), values[i], &fn->param_vars[i], drop_rec, drop_rec && has_w, has_m);
  }
}

/* The reader of a function that returns an address: the function is called with the address of each argument the
 * reader was given, and the part is loaded as a borrowed value. */
static bool lower_reader(Lower *cx, const LowerInstance *instance, const MirFunc *stub) {
  LowerTarget place = instance->target;
  place.place = true;
  const uint32_t callee = lower_instance(cx, &place, instance->args, instance->nargs, NULL);
  if (callee == MIR_NONE || stub->nparams > LOWER_MAX_ARGS) return lower_fail(cx, "a reader could not be built");
  const MirFunc *real = &cx->module->funcs.ptr[callee];
  LowerFn fn = lower_fn_begin(cx, instance->target.module, stub, MFK_NORMAL, 0, false);
  MirValue args[LOWER_MAX_ARGS];
  mir_b_params(&fn.b, args, stub->nparams);
  fn.b.func.loc.file = MIR_NONE; /* an adapter with no source of its own: no frame in a fault trace */
  for (uint32_t i = 0; i < stub->nparams; i++) {
    if (real->params[i].ty == MIR_PTR && stub->params[i].ty != MIR_PTR) args[i] = mir_b_ptr_of(&fn.b, args[i]);
  }
  const MirValue addr = mir_b_call(&fn.b, callee, args, stub->nparams);
  fn_unwind_site(&fn, addr); /* a fault inside leaves no address to read */
  MirValue part;
  if (lower_target_place(cx, &instance->target) == MS_PLACE_NULLABLE) {
    /* `&T?`: no part behind a null address, else a view of the part as the present case. */
    part = lower_opt_view_at(&fn.b, addr, stub->ret);
  } else {
    part = mir_ty_data(cx->module, stub->ret)->kind == MK_VOID ? mir_b_unit(&fn.b) : mir_b_load(&fn.b, addr, stub->ret);
  }
  MirValue out = part;
  if (!stub->ret_borrowed && mir_needs_drop(cx->module, stub->ret)) {
    /* The reader's own result convention is not a plain borrow (an interface or nullable view): hand the part on
     * the way a `return` of a borrowed place does. */
    const MirTyData *rd = mir_ty_data(cx->module, stub->ret);
    out = rd->kind == MK_IFACE ? mir_b_emit1(&fn.b, MOP_IfaceOwn, part, mir_imm_none(), stub->ret)
          : mir_tydata_is_alt(rd) ? mir_b_emit1(&fn.b, MOP_AltBorrow, part, mir_imm_none(), stub->ret) : mir_b_clone(&fn.b, part, stub->ret);
    mir_b_disown(&fn.b, out);
  }
  mir_b_ret(&fn.b, out);
  return lower_fn_finish(&fn, instance->func, true, MFK_NORMAL, (MirLinkage)cx->module->funcs.ptr[instance->func].linkage, "a reader could not be built");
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
  if (instance.nargs > 0 && ms_own_moves_instance(cx->program, target->module, target->node, target->func, vars, instance.args, instance.nargs, &moved_at, &moved_name)) {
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
  const MsFacts *facts = &cx->program->modules.ptr[target->module].facts;
  const uint32_t nvars = facts->local_counts != NULL ? facts->local_counts[target->node] : 0;
  LowerFn fn = lower_fn_begin(cx, target->module, &stub, MFK_NORMAL, nvars, true);
  fn.func = target->func;
  fn.place = target->place;
  fn.place_nullable = target->place && lower_target_place(cx, target) == MS_PLACE_NULLABLE;
  fn.keeps_scoped = stub.keeps_scoped;
  fn.b.func.closer = stub.closer;
  fn.subst = (LowerSubst){vars, instance.args, instance.nargs};
  fn.decl_void = target->entry && ms_ty_is(&cx->program->types, ms_ty_result(&cx->program->types, target->ty), MS_BUILTIN_Void);
  fn.ret_checked = ms_ty_subst(&cx->program->types, ms_ty_result(&cx->program->types, target->ty), vars, instance.args, instance.nargs);
  const MirTyData *ret_kind = mir_ty_data(cx->module, stub.ret);
  fn.returns_view = stub.ret_view && (ret_kind->kind == MK_IFACE ||
                    (ret_kind->is_opt && mir_ty_data(cx->module, ret_kind->elem)->kind == MK_IFACE));
  fn_find_shared(&fn, target->func->body);
  bind_params(&fn, target);
  const bool ok = fn_stmts(&fn, target->func->body) && !fn.failed;
  fn_finish_body(&fn, false);
  if (!lower_fn_finish(&fn, instance.func, ok, (MirFuncKind)fn.b.func.kind, (MirLinkage)cx->module->funcs.ptr[instance.func].linkage, "a function could not be built")) return false;
  cx->instances.ptr[index].lowered = true;
  return true;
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
    if (!lower_lambda_bodies(cx, &progressed) || !lower_default_bodies(cx, &progressed) || !lower_glue_bodies(cx, &progressed)) return false;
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
  lower_instance_list_free(&cx->instances); lower_lambda_list_free(&cx->lambdas);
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
