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

LowerTarget lower_symbol_target(const Lower *cx, MsSymbolId symbol) {
  const MsSymbol *entry = &cx->program->symbols.ptr[symbol];
  LowerTarget target = {.module = entry->module, .node = entry->decl->id, .func = &entry->decl->u.fn, .name = entry->name, .ty = entry->ty, .receiver = MS_TY_NONE};
  if (entry->var_count > 0) {
    target.variables = cx->program->symbol_vars.ptr + entry->var_at;
    target.nvariables = entry->var_count;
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

static const MsExpr *fn_written_arg(const MsExpr *call, MsNode node) {
  for (uint32_t i = 0; i < call->u.call.args.len; i++) {
    if (call->u.call.args.ptr[i].value->id == node) return call->u.call.args.ptr[i].value;
  }
  const MsExpr *callee = call->u.call.callee->kind == MS_E_APPLY ? call->u.call.callee->u.apply.left : call->u.call.callee;
  return callee->kind == MS_E_MEMBER && callee->u.member.left->id == node ? callee->u.member.left : NULL;
}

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
    return hir_declared_ref_result(c->cx->program, &call->callee) || native_returns_element(c, call, value);
  }
  const MsTyTable *types = &c->cx->program->types;
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) {
    return call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION &&
           ms_ty_result_ref(types, call->callee_ty) && !call_source_check(c, call, value, true);
  }
  if (c->depth >= 4) return false;
  const MsFunc *callee = hir_find_func(c->cx->program, &call->callee);
  if (callee == c->func) return true;
  if (callee != NULL && (callee->bodiless || callee->external)) {
    return hir_declared_ref_result(c->cx->program, &call->callee) || native_returns_element(c, call, value);
  }
  if (callee == NULL || !hir_result_is_borrowed(c->cx->program, call->callee.decl.module, call->callee.decl.node) ||
      (call->callee.kind == MS_REF_METHOD && ms_method_of_func(callee)->consuming)) return false;
  const MsTy sig = ms_facts_type(&c->cx->program->modules.ptr[call->callee.decl.module].facts, call->callee.decl.node);
  if (takes_owned_param(types, call->callee_ty, callee)) return false;
  const MsTy res = sig != MS_TY_NONE && ms_ty_kind(types, sig) == MS_TY_FUNCTION ? ms_ty_result(types, sig) : MS_TY_NONE;
  return !call_source_check(c, call, value, true) && returns_places(c->cx, call->callee.decl.module, callee, res, c->depth + 1, c->boxed);
}

static bool returns_a_place(const PlaceReturns *c, const MsExpr *value) {
  if (value->kind == MS_E_NAME) {
    const MsRef *ref = ms_facts_ref(c->facts, value->id);
    return ref != NULL && (ref->kind == MS_REF_PARAM || ref->kind == MS_REF_LOCAL || ref->kind == MS_REF_CONSTANT);
  }
  if (value->kind == MS_E_CALL) return call_borrows(c, value);
  if (value->kind == MS_E_BINARY && value->op == MS_B_OR &&
      ms_ty_is(&c->cx->program->types, ms_facts_type(c->facts, value->u.bin.left->id), MS_BUILTIN_Nullable)) {
    const MsExpr *left = value->u.bin.left;
    const bool held = left->kind == MS_E_CALL && hir_native_get(c->cx->program, c->facts, left) != HIR_NATIVE_GET_NONE;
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
  if (cl->found || stmt->kind != MS_S_BIND || stmt->u.bind.pattern->kind != MS_P_NAME) return;
  const MsExpr *val = stmt->u.bind.value;
  if (!stmt->u.bind.is_mutable && val != NULL && (val->kind == MS_E_CALL || val->kind == MS_E_INDEX)) {
    const HirNativeGet ng = hir_native_get(cl->cx->program, cl->facts, val);
    if (ng == HIR_NATIVE_GET_LIST || ng == HIR_NATIVE_GET_MAP) return;
    const MsCall *call = ms_facts_call(cl->facts, val->id);
    if (call != NULL &&
        (hir_declared_view_result(cl->cx->program, &call->callee) ||
         (call->callee_ty != MS_TY_NONE && ms_ty_kind(&cl->cx->program->types, call->callee_ty) == MS_TY_FUNCTION &&
          ms_ty_result_ref(&cl->cx->program->types, call->callee_ty)))) {
      return;
    }
  }
  const MsTy bound = ms_facts_type(cl->facts, stmt->u.bind.pattern->id);
  const MsTy concrete = bound == MS_TY_NONE ? bound : ms_ty_subst((MsTyTable *)&cl->cx->program->types, bound, cl->subst->vars, cl->subst->args, cl->subst->count);
  MsCloser inst;
  if (concrete != MS_TY_NONE && hir_closer_of(cl->cx->program, concrete, &inst)) cl->found = true;
}

static bool borrows_result(Lower *cx, const LowerTarget *target, const LowerSubst *subst, MirTy ret, const MirParam *params, uint32_t count) {
  const MirTyData *rd = mir_ty_data(cx->module, ret);
  const MsTypeRef *written = target->func != NULL ? target->func->result : NULL;
  if (target->entry || (mir_ty_is_list(cx->module, ret, NULL) && written != NULL && !written->is_ref)) return false;
  const MsTy result = ms_ty_subst(&cx->program->types, ms_ty_result(&cx->program->types, target->ty), subst->vars, subst->args, subst->count);
  const bool holds_res = result != MS_TY_NONE && ms_check_holds_resource(cx->program, result);
  if (lower_target_place(cx, target) != HIR_PLACE_NONE && !target->place && holds_res) return true;
  BodyCloses cl = {cx, &cx->program->modules.ptr[target->module].facts, subst, false};
  ms_walk_block(&(const MsVisitor){.ctx = &cl, .stmt = note_body_closes}, target->func->body);
  if (cl.found || !hir_result_is_borrowed(cx->program, target->module, target->node) ||
      !(mir_needs_clone(cx->module, ret) || holds_res)) return false;
  for (uint32_t i = 0; i < count; i++) if (params[i].mode == MM_MOVE) return false;
  return returns_places(cx, target->module, target->func, ms_ty_result(&cx->program->types, target->ty), 0,
                        rd->is_opt && mir_ty_opt_boxed(cx->module, rd->elem));
}

static bool ty_has_borrowed_bytes_in(const MirModule *m, MirTy ty, bool in_borrow, MirTyList *path) {
  if (ty == MIR_NONE) return false;
  for (size_t i = 0; i < path->len; i++) if (path->ptr[i] == ty) return false;
  mir_tylist_push(path, ty);
  bool found = false;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d != NULL && d->kind == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    found = (in_borrow && td->bytes) ||
            (td->seq_elem1 != 0 && ty_has_borrowed_bytes_in(m, td->seq_elem1 - 1, in_borrow, path));
    for (uint32_t i = 0; i < td->nfields && !found; i++)
      found = ty_has_borrowed_bytes_in(m, td->fields[i].ty, in_borrow || td->fields[i].borrowed, path);
  } else if (d != NULL && d->kind == MK_ALTERNATIVE) {
    const MirAltDef *ad = &m->alts.ptr[d->id];
    for (uint32_t c = 0; c < ad->ncases && !found; c++)
      for (uint32_t f = 0; f < ad->cases[c].nfields && !found; f++)
        found = ty_has_borrowed_bytes_in(m, ad->cases[c].fields[f].ty, in_borrow || ad->cases[c].fields[f].borrowed, path);
  }
  mir_tylist_truncate(path, path->len - 1);
  return found;
}

static bool ty_has_borrowed_bytes(const MirModule *m, MirTy ty, bool top_borrow) {
  MirTyList path = {0};
  const bool found = ty_has_borrowed_bytes_in(m, ty, top_borrow, &path);
  mir_tylist_free(&path);
  return found;
}

static bool ty_has_str_in(const MirModule *m, MirTy ty, MirTyList *path) {
  if (ty == MIR_STR) return true;
  if (ty == MIR_NONE) return false;
  for (size_t i = 0; i < path->len; i++) if (path->ptr[i] == ty) return false;
  mir_tylist_push(path, ty);
  bool found = false;
  const MirTyData *d = mir_ty_data(m, ty);
  if (d != NULL && d->kind == MK_TYPE) {
    const MirTypeDef *td = &m->type_defs.ptr[d->id];
    for (uint32_t i = 0; i < td->nfields && !found; i++) found = ty_has_str_in(m, td->fields[i].ty, path);
  } else if (d != NULL && d->kind == MK_ALTERNATIVE) {
    const MirAltDef *ad = &m->alts.ptr[d->id];
    for (uint32_t c = 0; c < ad->ncases && !found; c++)
      for (uint32_t f = 0; f < ad->cases[c].nfields && !found; f++) found = ty_has_str_in(m, ad->cases[c].fields[f].ty, path);
  }
  mir_tylist_truncate(path, path->len - 1);
  return found;
}

static bool has_held_str_param(Lower *cx, const LowerSubst *subst, const MsTyParam *params, uint32_t count) {
  MirTyList path = {0};
  bool found = false;
  for (uint32_t i = 0; i < count && !found; i++) {
    if ((params[i].flags & MS_PARAM_HOLD) != 0) found = ty_has_str_in(cx->module, lower_type(cx, subst, params[i].ty), &path);
  }
  mir_tylist_free(&path);
  return found;
}

static bool target_keeps_ref(Lower *cx, const LowerTarget *target, const LowerSubst *subst, const MsTyParam *params, uint32_t count) {
  if (target->func == NULL || target->func->external || target->func->bodiless) return false;
  const MirTy ret = lower_type(cx, subst, ms_ty_result(&cx->program->types, target->ty));
  if (mir_ty_holds_ref(cx->module, ret)) return true;
  if (lower_target_place(cx, target) == HIR_PLACE_NONE && has_held_str_param(cx, subst, params, count) &&
      ty_has_borrowed_bytes(cx->module, ret, hir_type_ref_has_ref(target->func->result)))
    return true;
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
  MirTy *var_pointees = NULL;
  const bool keeps = target_keeps_ref(cx, target, &subst, params, count);
  for (uint32_t i = 0; i < count; i++) {
    /* A function that returns the address of a part takes every parameter it does not consume by address. The part
     * is inside a `hold` one, but the check that says so gives up on some bodies (a method of a type set that
     * returns another parameter, issue 8761), and those must keep an address to return. */
    const bool by_address = param_by_address(target->place, keeps, params[i].flags);
    const MirTy val_ty = lower_type(cx, &subst, params[i].ty);
    const uint8_t mode = (uint8_t)((params[i].flags & MS_PARAM_MOVE) != 0 ? MM_MOVE
                                   : (params[i].flags & MS_PARAM_VAR) != 0 ? MM_VAR : MM_BORROW);
    mp[i] = (MirParam){by_address ? MIR_PTR : val_ty, mode};
    if (mode == MM_VAR) {
      if (var_pointees == NULL) var_pointees = MS_ARENA_NEW_ARRAY(&cx->module->arena, MirTy, (size_t)count + 1);
      var_pointees[i] = val_ty;
    }
  }
  const MsTypeRef *wr = target->func != NULL ? target->func->result : NULL;
  const MirTy plain_ret = lower_type(cx, &subst, ms_ty_result(types, target->ty));
  const MirTy view_ret = wr != NULL && target->func->body.len != 0 && hir_written_ok_is_ref(cx->program, wr) &&
                         hir_result_is_borrowed(cx->program, target->module, target->node)
                         ? lower_result_view(cx, &subst, ms_ty_result(types, target->ty)) : plain_ret;
  const MirTy ret = target->place ? MIR_PTR : target->entry && view_ret == MIR_VOID ? MIR_INT : view_ret;
  MirFunc func;
  mir_func_init(cx->module, &func, instance_name(cx, target, args, nargs), mp, count, ret);
  func.var_pointees = var_pointees;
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
  const MirParam *real_params = cx->module->funcs.ptr[callee].params;
  for (uint32_t i = 0; i < stub->nparams; i++) {
    const uint8_t flags = i < pcount ? params[i].flags : 0;
    if (real_params[i].ty == MIR_PTR && !param_by_address(false, keeps, flags)) args[i] = mir_b_ptr_of(&b, args[i]);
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
  uint8_t move_reason = 0;
  if (instance.nargs > 0 && hir_moves_instance(cx->program, target->module, target->node, target->func, vars, instance.args, instance.nargs, &moved_at, &moved_name, &move_reason)) {
    const MsSpan name = ms_names_span(cx->program->names, moved_name), file = cx->module->files.ptr[file_id];
    const char *msg =
        move_reason == 1 ? "%.*s:%u:%u: `%.*s` owns a resource and cannot be copied; move it only at its last use"
        : move_reason == 2
            ? "%.*s:%u:%u: `%.*s` is moved or cloned to escape here, but its parameter only borrows a function value; declare the parameter `move`"
            : "%.*s:%u:%u: `%.*s` is moved here, but its parameter only borrows it, and a resource cannot be moved out of a borrow; declare the parameter `move`";
    return lower_user_fail(cx, msg, (int)file.len, (const char *)file.ptr, moved_at.line, moved_at.column,
                           (int)name.len, (const char *)name.ptr);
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
    const uint32_t unw_ext =
        mir_extern_get(cx->module, ms_span_of_text("msrt_unwinding"), NULL, 0, MIR_BOOL, true, MR_UNWINDING);
    const MirBlock unw_bb = mir_b_new_block(&b), ok_call = mir_b_new_block(&b);
    mir_b_cond_seal(&b, mir_b_call_rt(&b, unw_ext, NULL, 0), unw_bb, ok_call);
    mir_b_switch_to(&b, unw_bb);
    mir_b_ret(&b, mir_b_iconst(&b, 0));
    mir_b_switch_to(&b, ok_call);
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
