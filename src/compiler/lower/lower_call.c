/* compiler/lower/lower_call.c: calls to functions, methods, constructors, interfaces, and call defaults. */
#include "compiler/lower/lower_internal.h"
#include "compiler/syntax/parse.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_c_abi.h"

/* ---- default argument environments and callee resolution ---- */

LowerOuterEnv fn_env_capture(const LowerFn *fn) {
  return (LowerOuterEnv){fn->facts, fn->module_index, fn->file, fn->subst, fn_locals_save(fn), fn->default_call,
                         fn->default_args, fn->default_params, fn->default_has_self};
}

void fn_env_install(LowerFn *fn, const LowerOuterEnv *env) {
  fn->facts = env->facts;
  fn->module_index = env->module_index;
  fn->file = env->file;
  fn->subst = env->subst;
  fn->slots = env->locals.slots;
  fn->nvars = env->locals.nvars;
  fn->default_call = env->default_call;
  fn->default_args = env->default_args;
  fn->default_params = env->default_params;
  fn->default_has_self = env->default_has_self;
}

static const MsParam *declared_default(const MsDecl *decl, const MsParams *method, uint32_t case_index, MsNode node) {
  const MsParams *list = method != NULL ? method
                         : (decl != NULL && decl->kind == MS_D_FN) ? &decl->u.fn.params
                         : (decl != NULL && decl->kind == MS_D_TYPE) ? &decl->u.type.fields
                         : (decl != NULL && decl->kind == MS_D_ENUM && case_index < decl->u.enumeration.cases.len)
                             ? &decl->u.enumeration.cases.ptr[case_index]->fields : NULL;
  for (uint32_t i = 0; list != NULL && i < list->len; i++) {
    if (list->ptr[i]->def != NULL && list->ptr[i]->def->id == node) return list->ptr[i];
  }
  return NULL;
}

static const MsParam *module_default_param(const Lower *cx, uint32_t module, MsNode node) {
  const MsModuleInfo *info = &cx->program->modules.ptr[module];
  for (MsSymbolId id = info->symbols_from; id < info->symbols_to; id++) {
    const MsDecl *decl = cx->program->symbols.ptr[id].decl;
    if (decl == NULL) continue;
    if (decl->kind == MS_D_FN) {
      const MsParam *found = declared_default(decl, NULL, 0, node);
      if (found != NULL) return found;
    } else if (decl->kind == MS_D_INTERFACE) {
      for (uint32_t at = 0; at < decl->u.iface.methods.len; at++) {
        const MsParam *found = declared_default(NULL, &decl->u.iface.methods.ptr[at]->func.params, 0, node);
        if (found != NULL) return found;
      }
    }
  }
  return NULL;
}

static void callee_of(const LowerFn *fn, const MsCall *call, const MsMethodEntry **method_out, MsSymbolId *sym_out) {
  const bool is_meth = call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_NATIVE;
  const MsMethodEntry *m = is_meth ? fn_method_entry(fn->cx, call->callee.decl.module, call->callee.decl.node) : NULL;
  *method_out = m;
  *sym_out = m != NULL ? 0 : fn_symbol_at(fn->cx, call->callee.decl);
}

static const MsParam *default_param(const LowerFn *fn, const MsCall *call, const MsCallArg *arg) {
  const MsMethodEntry *method = NULL;
  MsSymbolId callee_id = 0;
  callee_of(fn, call, &method, &callee_id);
  const MsDecl *decl = callee_id != 0 ? fn->cx->program->symbols.ptr[callee_id].decl : NULL;
  const MsParams *mp = fn->default_params != NULL ? fn->default_params : method != NULL ? &method->source->func.params : NULL;
  const MsParam *param = declared_default(decl, mp, call->callee.index, arg->node.node);
  return param != NULL ? param : module_default_param(fn->cx, arg->node.module, arg->node.node);
}

static void find_try(void *ctx, const MsExpr *expr) {
  if (expr->kind == MS_E_UNARY && expr->op == MS_U_TRY) *(bool *)ctx = true;
}

static bool call_default_tries(const LowerFn *fn, const MsCall *call) {
  bool found = false;
  const MsVisitor visitor = {.ctx = &found, .expr = find_try};
  for (uint32_t at = 0; at < call->arg_count && !found; at++) {
    const MsParam *param = call->args[at].source == MS_ARG_DEFAULT ? default_param(fn, call, &call->args[at]) : NULL;
    if (param != NULL && param->def != NULL) ms_walk_expr(&visitor, param->def);
  }
  return found;
}

static MirValue try_caller_default(LowerFn *fn, uint32_t def_mod, const MsExpr *expr, const LowerOuterEnv *saved) {
  if (expr == NULL || expr->kind != MS_E_CALL) return MIR_NONE;
  const Lower *cx = fn->cx;
  const MsCall *call = ms_facts_call(&cx->program->modules.ptr[def_mod].facts, expr->id);
  if (call == NULL || call->arg_count != 0) return MIR_NONE;
  const MsSymbol *sym = &cx->program->symbols.ptr[fn_symbol_at(cx, call->callee.decl)];
  const MsSpan file = ms_names_span(cx->program->names, cx->program->modules.ptr[sym->module].file);
  const MsSpan name = ms_names_span(cx->program->names, sym->name);
  const bool frame = ms_span_is_text(name, "caller_frame") && ms_span_ends_with_text(file, "concurrency/promise.ms");
  const bool site = !frame && ms_span_is_text(name, "caller_site") && ms_span_ends_with_text(file, "test/test.ms");
  if (!frame && !site) return MIR_NONE;
  fn_env_install(fn, saved);
  const MsSpan caller_file = ms_names_span(cx->program->names, cx->program->modules.ptr[fn->module_index].file);
  const MirLoc here = fn->stmt_loc.line != 0 ? fn->stmt_loc : fn->b.loc;
  MsStrBuild text = ms_strbuild_new();
  if (frame) {
    const MsSpan fn_name = ms_names_span(&cx->module->names, fn->b.func.display != MS_NAME_EMPTY ? fn->b.func.display : fn->b.func.name);
    ms_strbuild_printf(&text, "%.*s:%u in %.*s", (int)caller_file.len, (const char *)caller_file.ptr, here.line, (int)fn_name.len, (const char *)fn_name.ptr);
  } else {
    ms_strbuild_printf(&text, "%.*s:%u:%u", (int)caller_file.len, (const char *)caller_file.ptr, here.line, here.col);
  }
  const MirValue literal = mir_b_str_lit(&fn->b, ms_strbuild_span(&text));
  ms_strbuild_free(&text);
  return literal;
}

static LowerSubst default_subst(const LowerFn *fn, const MsCall *call, const MsMethodEntry *method,
                                const MsSymbol *owner, const LowerOuterEnv *saved) {
  MsTyTable *types = &fn->cx->program->types;
  MsArena *arena = &fn->cx->program->arena;
  LowerSubst subst = fn->subst;
  const MsTy *own_vars = owner != NULL ? fn->cx->program->symbol_vars.ptr + owner->var_at : NULL;
  uint32_t own_count = owner != NULL ? owner->var_count : 0;
  if (method != NULL && method->variables.len >= method->shared) {
    own_count = (uint32_t)(method->variables.len - method->shared);
    own_vars = own_count == 0 ? NULL : method->variables.ptr + method->shared;
  }
  if (fn->default_params != NULL && fn->default_vars.count != 0) {
    subst = fn->default_vars;
  } else if (own_count != 0 && own_count == call->type_arg_count) {
    MsTy *own_args = MS_ARENA_NEW_ARRAY(arena, MsTy, own_count);
    for (uint32_t at = 0; at < own_count; at++) {
      own_args[at] = ms_ty_subst(types, call->type_args[at], saved->subst.vars, saved->subst.args, saved->subst.count);
    }
    subst = (LowerSubst){own_vars, own_args, own_count};
  }
  if (method != NULL && method->shared != 0 && call->arg_count > ms_ty_param_count(types, call->callee_ty) &&
      call->args[0].source == MS_ARG_WRITTEN && fn->default_params == NULL) {
    const MsTy receiver = ms_ty_subst(types, ms_facts_type(saved->facts, call->args[0].node.node),
                                      saved->subst.vars, saved->subst.args, saved->subst.count);
    if (ms_ty_arg_count(types, receiver) >= method->shared) {
      const size_t total = method->shared + subst.count;
      MsTy *vars = MS_ARENA_NEW_ARRAY(arena, MsTy, total * 2 + 1);
      for (size_t at = 0; at < method->shared; at++) { vars[at] = method->variables.ptr[at]; vars[total + at] = ms_ty_args(types, receiver)[at]; }
      for (size_t at = 0; at < subst.count; at++) { vars[method->shared + at] = subst.vars[at]; vars[total + method->shared + at] = subst.args[at]; }
      subst = (LowerSubst){vars, vars + total, total};
    }
  }
  return subst;
}

MirValue fn_default_argument(LowerFn *fn, const MsCall *call, const MsCallArg *arg, MirTy expected, const LowerOuterEnv *outer) {
  FN_PUSH(fn, fn->outer, fn->nouter, fn->outer_cap, *outer);
  const LowerOuterEnv saved = fn_env_capture(fn);
  const MirTy saved_hint = fn->hint;
  fn->facts = &fn->cx->program->modules.ptr[arg->node.module].facts;
  fn->file = lower_file(fn->cx, arg->node.module);
  fn->module_index = arg->node.module;
  const MsMethodEntry *method = NULL;
  MsSymbolId callee_id = 0;
  callee_of(fn, call, &method, &callee_id);
  const MsParam *param = default_param(fn, call, arg);
  const MirValue caller_pos = param != NULL ? try_caller_default(fn, arg->node.module, param->def, &saved) : MIR_NONE;
  if (caller_pos != MIR_NONE) { fn->nouter--; return caller_pos; }
  fn->hint = expected;
  const MsSymbol *owner = callee_id != 0 ? &fn->cx->program->symbols.ptr[callee_id] : NULL;
  fn->subst = default_subst(fn, call, method, owner, &saved);
  const uint32_t counted = fn->facts->local_counts != NULL && call->callee.kind != MS_REF_LOCAL ? fn->facts->local_counts[call->callee.decl.node] : 0;
  fn_slots_init(fn, counted > 16 ? counted : 16);
  fn->default_params = NULL;
  const MsName cname = method != NULL ? lower_trace_name(fn->cx, method->receiver, method->name)
                       : owner != NULL ? lower_trace_name(fn->cx, MS_TY_NONE, owner->name) : MS_NAME_EMPTY;
  const uint32_t outer_scope = fn->b.loc.scope;
  if (cname != MS_NAME_EMPTY) (void)mir_b_open_scope(&fn->b, cname, fn->file, fn->b.loc.line);
  const MirValue value = param != NULL ? fn_expr(fn, param->def, LW_MOVE) : MIR_NONE;
  mir_b_close_scope(&fn->b, outer_scope);
  fn_env_install(fn, &saved);
  fn->hint = saved_hint;
  fn->nouter--;
  return value;
}

bool fn_default_param_place(const LowerFn *fn, const MsExpr *place, uint32_t *at) {
  const MsRef *ref = fn->default_call != NULL ? fn_name_fact(fn, place) : NULL;
  if (ref == NULL || ref->kind != MS_REF_PARAM || (fn->default_has_self && ref->local == 0)) return false;
  *at = fn->default_has_self ? ref->local - 1 : ref->local;
  return *at < fn->default_call->arg_count && (fn->default_call->args[*at].flags & MS_PARAM_VAR) == 0 && fn->default_args[*at] != MIR_NONE;
}

/* ---- written argument queries, ordering, and 3-phase lowering ---- */

const MsExpr *fn_written_arg(const MsExpr *call, MsNode node) {
  for (uint32_t i = 0; i < call->u.call.args.len; i++) if (call->u.call.args.ptr[i].value->id == node) return call->u.call.args.ptr[i].value;
  const MsExpr *callee = fn_call_callee(call);
  return callee->kind == MS_E_MEMBER && callee->u.member.left->id == node ? callee->u.member.left : NULL;
}

static bool native_takes_place(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MsExpr *written) {
  const MsExpr *callee = fn_call_callee(expr);
  if ((call->callee.kind != MS_REF_NATIVE && call->callee.kind != MS_REF_METHOD) || written == NULL ||
      callee->kind != MS_E_MEMBER || written != callee->u.member.left) return false;
  const MsTy receiver = fn_read_type(fn, written);
  return fn_is_standard_ty(fn->cx, receiver) && fn_place_changeable(fn, written) &&
         fn_native_changes_receiver(fn, receiver, ms_names_span(fn->cx->program->names, callee->u.member.name));
}

bool fn_arg_moves(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index, const MsExpr *written) {
  if ((call->callee.kind == MS_REF_TYPE && !ms_own_look_field(fn->cx->program, call, index)) || call->callee.kind == MS_REF_CASE) return true;
  if (index == 0 && call->callee.kind == MS_REF_METHOD && written == fn_call_callee(expr)->u.member.left) {
    const MsMethodEntry *e = fn_method_entry(fn->cx, call->callee.decl.module, call->callee.decl.node);
    if (e != NULL && e->source->consuming) return true;
  }
  return (call->args[index].flags & MS_PARAM_MOVE) != 0;
}

static bool written_before(const MsExpr *call, const MsCall *fact, uint32_t a, uint32_t b) {
  const MsExpr *left = fact->args[a].source == MS_ARG_WRITTEN ? fn_written_arg(call, fact->args[a].node.node) : NULL;
  const MsExpr *right = fact->args[b].source == MS_ARG_WRITTEN ? fn_written_arg(call, fact->args[b].node.node) : NULL;
  if (left == NULL || right == NULL) return left != NULL && right == NULL;
  const MsPos from = ms_expr_start(left), to = ms_expr_start(right);
  return from.line != to.line ? from.line < to.line : from.column < to.column;
}

static bool owning_constructor(const MsCall *call) { return call->callee.kind == MS_REF_TYPE || call->callee.kind == MS_REF_CASE; }
static bool held_across(const MsCall *call, bool native) {
  return native && (call->callee.kind == MS_REF_NATIVE || call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_FUNCTION);
}

static const MsTyParam *declared_param(const MsTyTable *types, const MsCall *call, uint32_t index) {
  const size_t declared = ms_ty_param_count(types, call->callee_ty);
  return &ms_ty_params(types, call->callee_ty)[index >= call->arg_count - declared ? index - (call->arg_count - declared) : 0];
}

static MirValue arg_default(LowerFn *fn, const MsCall *call, const MsCallArg *arg, uint32_t index, MirValue *out, MirValue *pending) {
  const MsTyParam *param = declared_param(&fn->cx->program->types, call, index);
  if (arg->node.node == 0 && fn_c_array_info(fn, param->ty, NULL, NULL)) return fn_c_zero(fn, fn_type(fn, param->ty));
  const bool outer_has_self = fn->default_has_self;
  const LowerOuterEnv caller = fn_env_capture(fn);
  fn->default_has_self = false;
  fn->default_call = call;
  fn->default_args = out;
  const DefaultExit *saved_exit = fn->default_exit;
  fn->default_exit = fn->call_exit != NULL ? fn->call_exit : saved_exit;
  const MirValue value = fn_default_argument(fn, call, arg, fn_type(fn, param->ty), &caller);
  fn->default_exit = saved_exit;
  fn->default_call = NULL;
  fn->default_args = NULL;
  fn->default_has_self = outer_has_self;
  if (owning_constructor(call) && value != MIR_NONE) *pending = fn_pending_own(fn, fn_subst(fn, param->ty), value);
  return value;
}

static MirValue arg_special(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index, bool missing) {
  const MsTyParam *param = declared_param(&fn->cx->program->types, call, index);
  if (missing) {
    const MirValue value = fn_missing_value(fn, expr->pos);
    return value != MIR_NONE && (param->flags & MS_PARAM_LIFTED) != 0
               ? mir_b_opt_some(&fn->b, value, mir_ty_opt(fn->cx->module, fn_val_ty(fn, value)))
               : value;
  }
  if (fn_c_array_info(fn, param->ty, NULL, NULL)) return fn_c_zero(fn, fn_type(fn, param->ty));
  MirTy ty = fn_type(fn, param->ty);
  if (call->callee.kind == MS_REF_TYPE && mir_is_c_struct(fn->cx->module, fn_type(fn, ms_ty_result(&fn->cx->program->types, call->callee_ty)))) {
    const MirValue z = fn_c_zero(fn, ty);
    if (z != MIR_NONE) return z;
  }
  if ((param->flags & MS_PARAM_LIFTED) != 0 && ty != MIR_VOID && fn_ty_data(fn, ty)->is_opt == false) ty = mir_ty_opt(fn->cx->module, ty);
  return ty == MIR_VOID ? mir_b_unit(&fn->b) : mir_b_opt_none(&fn->b, ty);
}

/* The modes of argument `index` of `call`. A method's receiver carries its modes on the method, not in the argument list. */
static uint8_t arg_modes(LowerFn *fn, const MsCall *call, uint32_t index) {
  const MsMethodEntry *method = call->callee.kind == MS_REF_METHOD && index == 0 ? ms_check_method_at(fn->cx->program, call->callee.decl.module, call->callee.decl.node) : NULL;
  return method == NULL ? call->args[index].flags
                        : (uint8_t)((method->source->holding ? MS_PARAM_HOLD : 0) | (method->source->consuming ? MS_PARAM_MOVE : 0) | (method->source->mutating ? MS_PARAM_VAR : 0));
}

/* Whether the function or method `call` names takes argument `index` by address (`lower_held_by_address`). */
bool fn_held_by_address(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index) {
  const MsTyTable *types = &fn->cx->program->types;
  if ((call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) || call->callee_ty == MS_TY_NONE ||
      ms_ty_kind(types, call->callee_ty) != MS_TY_FUNCTION) return false;
  const MsFunc *func = ms_own_find_func(fn->cx->program, &call->callee);
  const uint8_t flags = arg_modes(fn, call, index);
  if (func == NULL || func->external || func->bodiless || !lower_held_by_address(true, flags)) return false;
  const MsTy callee = fn_subst(fn, call->callee_ty), result = ms_ty_result(types, callee);
  if (result != MS_TY_NONE && mir_ty_holds_ref(fn->cx->module, fn_type(fn, result))) return true;
  const uint32_t declared = (uint32_t)ms_ty_param_count(types, callee), receivers = call->arg_count - declared;
  for (uint32_t at = 0; at < call->arg_count && declared <= call->arg_count; at++) {
    if ((arg_modes(fn, call, at) & MS_PARAM_VAR) == 0) continue;
    const MsExpr *receiver = at < receivers && expr->u.call.callee->kind == MS_E_MEMBER ? expr->u.call.callee->u.member.left : NULL;
    const MsTy ty = at >= receivers ? ms_ty_params(types, callee)[at - receivers].ty : receiver != NULL ? fn_subst(fn, fn_read_type(fn, receiver)) : MS_TY_NONE;
    if (ty != MS_TY_NONE && mir_ty_holds_ref(fn->cx->module, fn_type(fn, ty))) return true;
  }
  return false;
}

static bool lower_args(LowerFn *fn, const MsExpr *expr, const MsCall *call, MirValue *out, VarSlot *slots,
                       uint32_t *nslots, bool receiver_var, bool native, MirValue *held) {
  uint32_t order_buf[LOWER_MAX_ARGS], *order = call->arg_count > LOWER_MAX_ARGS ? MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint32_t, call->arg_count) : order_buf;
  MirValue pend_buf[LOWER_MAX_ARGS], *pending = call->arg_count > LOWER_MAX_ARGS ? MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, call->arg_count) : pend_buf;
  MirValue receiver_slot = MIR_NONE;
  for (uint32_t at = 0; at < call->arg_count; at++) {
    out[at] = pending[at] = MIR_NONE;
    uint32_t place = at;
    while (place > 0 && written_before(expr, call, at, order[place - 1])) { order[place] = order[place - 1]; place--; }
    order[place] = at;
  }
  const MsTyTable *types = &fn->cx->program->types;
  const size_t declared = call->callee_ty != MS_TY_NONE && ms_ty_kind(types, call->callee_ty) == MS_TY_FUNCTION ? ms_ty_param_count(types, call->callee_ty) : 0;
  for (uint32_t step = 0; step < 3 * call->arg_count; step++) {
    const uint32_t index = order[step % call->arg_count];
    const MsCallArg *arg = &call->args[index];
    const bool is_wr = arg->source == MS_ARG_WRITTEN;
    const bool by_slot = is_wr && slots != NULL &&
                         (((arg->flags & MS_PARAM_VAR) != 0 && (index > 0 || call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_NATIVE)) || (index == 0 && receiver_var)) && *nslots < call->arg_count;
    /* A `var` argument that is a place only takes its address after the other arguments ran; one that builds a value runs where it is written. */
    const MsExpr *built = by_slot ? fn_written_arg(expr, arg->node.node) : NULL;
    const bool builds = built != NULL && (built->kind == MS_E_LIST || built->kind == MS_E_MAP || built->kind == MS_E_CALL);
    const uint32_t phase = by_slot && !builds ? 1 : (arg->source == MS_ARG_DEFAULT ? 2 : 0);
    const MsExpr *written = (is_wr && (step < call->arg_count || phase == step / call->arg_count)) ? fn_written_arg(expr, arg->node.node) : NULL;
    if (step < call->arg_count && written != NULL &&
        (by_slot || (index == 0 && (call->callee.kind == MS_REF_METHOD || call->callee.kind == MS_REF_NATIVE)) || (arg->flags & MS_PARAM_VAR) != 0)) {
      fn_presolve_receiver_keys(fn, written);
    }
    if (phase != step / call->arg_count) continue;
    if (by_slot) {
      out[index] = written != NULL ? fn_var_slot(fn, written, &slots[*nslots], slots, *nslots) : MIR_NONE;
      *nslots += written != NULL;
      if (out[index] != MIR_NONE && written != NULL && slots[*nslots - 1].record == MIR_NONE && !slots[*nslots - 1].in_place && !fn_lend_writeback(fn, &slots[*nslots - 1])) return false;
    } else if (is_wr && written != NULL && fn_held_by_address(fn, expr, call, index)) {
      if (!fn_held_argument(fn, call, index, written, &out[index])) return false;
    } else if (is_wr) {
      const LowerWant want = fn_arg_moves(fn, expr, call, index, written) ? LW_MOVE : LW_BORROW;
      const MirTy saved_hint = fn->hint;
      const bool in_params = declared > 0 && index + declared >= call->arg_count && index + declared - call->arg_count < declared;
      const MsTy param_ms_ty = in_params ? ms_ty_params(types, call->callee_ty)[index + declared - call->arg_count].ty : MS_TY_NONE;
      if (written != NULL && (written->kind == MS_E_LIST || written->kind == MS_E_MAP) && in_params) fn->hint = fn_type(fn, param_ms_ty);
      const MirTy wanted = fn->hint;
      if (wanted != saved_hint && fn_ty_data(fn, wanted)->is_opt) fn->hint = fn_ty_data(fn, wanted)->elem;
      fn->placing_member = index == 0 && native_takes_place(fn, expr, call, written) ? written : NULL;
      out[index] = written != NULL ? fn_expr(fn, written, want) : MIR_NONE;
      fn->placing_member = NULL;
      fn->hint = saved_hint;
      if (fn->terminated && written != NULL && in_params) {
        const MirTy param = fn_type(fn, param_ms_ty);
        if (param != MIR_VOID) out[index] = fn_emit0(fn, MOP_Undef, mir_imm_none(), param);
      }
      if (wanted != saved_hint && out[index] != MIR_NONE && fn_ty_data(fn, wanted)->is_opt &&
          fn_val_ty(fn, out[index]) == fn_ty_data(fn, wanted)->elem) {
        out[index] = mir_b_opt_some(&fn->b, out[index], wanted);
      }
      if (want == LW_BORROW && out[index] != MIR_NONE && written != NULL) out[index] = fn_closing_temporary(fn, expr, index, written, out[index]);
      if (index == 0 && native && call->callee.kind == MS_REF_NATIVE && call->arg_count > 1 && want == LW_BORROW && written != NULL &&
          written->kind == MS_E_LIST && out[index] != MIR_NONE && fn_fresh_owner(fn, out[index])) {
        receiver_slot = fn_pending_own(fn, fn_subst(fn, fn_read_type(fn, written)), out[index]);
        if (receiver_slot != MIR_NONE) out[index] = mir_b_load(&fn->b, receiver_slot, fn_val_ty(fn, out[index]));
      }
      if (want == LW_MOVE && out[index] != MIR_NONE && written != NULL &&
          (written->kind == MS_E_CALL || written->kind == MS_E_LIST || (written->kind == MS_E_NAME && ms_facts_use(fn->facts, written->id) == MS_USE_MOVE)) &&
          (step + 1 < call->arg_count || held_across(call, native))) {
        MsTy checked = fn_subst(fn, fn_read_type(fn, written));
        if (in_params && fn_type(fn, checked) != fn_val_ty(fn, out[index])) checked = fn_subst(fn, param_ms_ty);
        pending[index] = fn_pending_own(fn, checked, out[index]);
      }
    } else if (arg->source == MS_ARG_DEFAULT) {
      out[index] = arg_default(fn, call, arg, index, out, &pending[index]);
    } else {
      out[index] = arg_special(fn, expr, call, index, arg->source == MS_ARG_MISSING_VALUE);
    }
    if (out[index] == MIR_NONE) return fn_fail(fn, "argument %u of the call at %u:%u has no value (callee kind %d)", index + 1, expr->pos.line, expr->pos.column, (int)call->callee.kind);
  }
  fn->receiver_slot = receiver_slot;
  for (uint32_t at = 0; at < call->arg_count; at++) {
    if (pending[at] == MIR_NONE) continue;
    if (held_across(call, native)) {
      held[at] = pending[at];
      const MirTy held_ty = fn_val_ty(fn, out[at]);
      const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
      out[at] = fn_load_or_take(fn, pending[at], held_ty, written != NULL && fn_arg_moves(fn, expr, call, at, written) && fn_drops(fn, held_ty));
    } else {
      out[at] = fn_pending_take(fn, pending[at], fn_val_ty(fn, out[at]));
    }
  }
  return true;
}

/* ---- callee resolution, interface dispatch, constructors, and call driver ---- */

const MsMethodEntry *fn_method_entry(const Lower *cx, uint32_t module, MsNode node) {
  for (size_t i = 0; i < cx->program->methods.len; i++) {
    const MsMethodEntry *e = &cx->program->methods.ptr[i];
    if (e->module == module && e->source->id == node) return e;
  }
  return NULL;
}

bool fn_callee_target(LowerFn *fn, const MsCall *call, LowerTarget *out) {
  Lower *cx = fn->cx;
  if (call->callee.kind == MS_REF_FUNCTION) {
    const MsSymbolId id = fn_symbol_at(cx, call->callee.decl);
    if (id == 0 || cx->program->symbols.ptr[id].native != MS_NATIVE_SOURCE) return false;
    *out = lower_symbol_target(cx, id);
    return true;
  }
  if (call->callee.kind != MS_REF_METHOD) return false;
  const MsMethodEntry *entry = fn_method_entry(cx, call->callee.decl.module, call->callee.decl.node);
  if (entry != NULL && ms_ty_param_count(&cx->program->types, call->callee_ty) > 0) {
    const MsTy receiver = fn_subst(fn, ms_ty_params(&cx->program->types, call->callee_ty)[0].ty);
    for (size_t i = 0; i < cx->program->methods.len; i++) {
      const MsMethodEntry *other = &cx->program->methods.ptr[i];
      if (other->module == entry->module && other->source->id == entry->source->id && other->receiver == receiver) { entry = other; break; }
    }
  }
  if (entry == NULL || entry->source->func.external) return false;
  *out = lower_method_target(entry);
  return true;
}

/* The instance of `target` that the call `expr` names, with a method's type arguments found from the call. */
uint32_t fn_target_instance(LowerFn *fn, const MsExpr *expr, const MsCall *call, const LowerTarget *target) {
  const MsExpr *callee_expr = fn_call_callee(expr);
  MsTy bound[16] = {0};
  const MsTy *targs = call->type_args;
  uint32_t ntargs = call->type_arg_count;
  if (target->variables != NULL) {
    if (target->nvariables > 16 || !ms_check_unify(&fn->cx->program->types, target->ty, fn_subst(fn, call->callee_ty), target->variables, target->nvariables, bound)) {
      return fn_fail_val(fn, "a method's type arguments could not be found from its call");
    }
    if (call->callee.kind == MS_REF_METHOD && target->receiver != MS_TY_NONE && callee_expr->kind == MS_E_MEMBER) {
      const MsTy recv = fn_subst(fn, fn_read_type(fn, callee_expr->u.member.left));
      (void)ms_check_unify(&fn->cx->program->types, target->receiver, recv, target->variables, target->nvariables, bound);
      const MsMethodEntry *entry = fn_method_entry(fn->cx, call->callee.decl.module, call->callee.decl.node);
      if (entry != NULL && entry->default_iface != 0 && entry->shared > 1) {
        (void)ms_check_infer_default_args(fn->cx->program, entry, ms_ty_unref(&fn->cx->program->types, recv), bound);
      }
    }
    targs = bound;
    ntargs = target->nvariables;
  }
  return lower_instance(fn->cx, target, targs, ntargs, &fn->subst);
}

static MsName operation_member_name(const LowerFn *fn, MsTy receiver, MsName member_name) {
  if (ms_span_is_text(ms_names_span(fn->cx->program->names, member_name), "[]=")) {
    const char *mapped = ms_ty_is(&fn->cx->program->types, receiver, MS_BUILTIN_Map) ? "add" : "set";
    (void)ms_names_find(fn->cx->program->names, ms_span_of_text(mapped), &member_name);
  }
  return member_name;
}

static MirValue call_bound_operation(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MsExpr *callee = fn_call_callee(expr);
  if (callee->kind != MS_E_MEMBER || call->arg_count == 0) return fn_fail_val(fn, "an interface operation needs an interface receiver");
  const MsTyTable *types = &fn->cx->program->types;
  const MsTy borrow = fn_subst(fn, fn_read_type(fn, callee->u.member.left)), receiver = ms_ty_unref(types, borrow);
  MsTy written[16] = {0};
  const uint32_t nwritten = expr->u.call.args.len < 16 ? (uint32_t)expr->u.call.args.len : 16;
  for (uint32_t at = 0; at < nwritten; at++) written[at] = ms_ty_unref(types, fn_subst(fn, fn_read_type(fn, expr->u.call.args.ptr[at].value)));
  MirValue read[LOWER_MAX_ARGS];
  if (receiver != borrow && call->arg_count <= LOWER_MAX_ARGS) {
    /* A type parameter that stands for a borrow: the operation is the borrowed value's, read through each borrow. */
    for (uint32_t at = 0; at < call->arg_count; at++) {
      const MirTyData *d = fn_ty_data(fn, fn_val_ty(fn, args[at]));
      read[at] = d->kind == MK_REF ? mir_b_load(&fn->b, args[at], d->elem) : args[at];
    }
    args = read;
  }
  const MsName op_name = operation_member_name(fn, receiver, callee->u.member.name);
  const uint32_t method = lower_operation_method(fn->cx, receiver, op_name, written, nwritten, fn_subst(fn, call->callee_ty), false);
  if (method != MIR_NONE && fn->cx->module->funcs.ptr[method].nparams == call->arg_count) {
    const MirValue result = mir_b_call(&fn->b, method, args, call->arg_count);
    fn_own_result(fn, result);
    return fn->cx->module->funcs.ptr[method].ret_borrowed && fn_drops(fn, ret) ? fn_clone(fn, result, ret) : result;
  }
  const MsSpan op = ms_names_span(fn->cx->program->names, op_name);
  if (call->arg_count == 1 && ret == fn_val_ty(fn, args[0]) && ms_span_is_text(op, "clone")) {
    return fn_drops(fn, ret) ? fn_clone(fn, args[0], ret) : args[0];
  }
  MirValue ans;
  /* A native whose result borrows the receiver is a view here too, as in a direct call (`fn_native_call`). */
  fn_native_returns_view(fn, receiver, op, ms_own_result_is_view(fn->cx->program, call));
  const bool native = fn_is_standard_ty(fn->cx, receiver) && fn_native_on(fn, callee->u.member.left, receiver, op, call->arg_count, args, ret, &ans);
  fn->native_view_of = 0;
  if (native) return ans;
  if ((ans = fn_value_operation(fn, op, args, call->arg_count, ret)) != MIR_NONE) return ans;
  if (fn_is_standard_ty(fn->cx, receiver) && (call->arg_count != 1 || ret != fn_val_ty(fn, args[0]))) return fn_native_call(fn, expr, call, args, ret);
  if (call->arg_count == 1 && ret == fn_val_ty(fn, args[0])) return fn_drops(fn, ret) ? fn_clone(fn, args[0], ret) : args[0];
  return fn_fail_val(fn, "the operation `%.*s` on a bound value is not lowered yet (receiver kind %d, builtin %d)",
                     (int)op.len, (const char *)op.ptr, (int)ms_ty_kind(&fn->cx->program->types, receiver), (int)ms_ty_builtin(&fn->cx->program->types, receiver));
}

uint32_t fn_operation_index(LowerFn *fn, const MsExpr *callee, uint32_t index) {
  if (callee->kind != MS_E_MEMBER) return index;
  const MsTy recv = fn_subst(fn, fn_read_type(fn, callee->u.member.left));
  const MsTyRow *row = ms_ty_row(&fn->cx->program->types, recv);
  const MsDef *def = row->def != 0 ? ms_defs_get(&fn->cx->program->defs, row->def) : NULL;
  const MsName want = operation_member_name(fn, recv, callee->u.member.name);
  for (uint32_t at = 0; def != NULL && at < def->operations.len; at++) if (def->operations.ptr[at].name == want) index = at;
  return index;
}

static MirValue call_operation(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ret) {
  const MirTyData *data = fn_ty_data(fn, fn_val_ty(fn, args[0]));
  if (data->kind != MK_IFACE) return call_bound_operation(fn, expr, call, args, ret);
  const MsExpr *callee = fn_call_callee(expr);
  if (callee->kind == MS_E_MEMBER && lower_name_is(fn->cx, callee->u.member.name, "clone") && call->arg_count == 1 && ret == fn_val_ty(fn, args[0])) {
    return fn_clone(fn, args[0], ret);
  }
  const uint32_t index = fn_operation_index(fn, callee, call->callee.index);
  const MirIfaceDef *iface = &fn->cx->module->ifaces.ptr[data->id];
  const MirTy declared = index < iface->nmethods ? iface->methods[index].ret : ret;
  const MsPlaceResult place = index < iface->nmethods && declared == MIR_PTR && ret != MIR_PTR ? ms_own_call_place(fn->cx->program, fn->facts, expr) : MS_PLACE_NONE;
  if (place != MS_PLACE_NONE) {
    /* The operation returns the address of a part: a call that only reads it goes through the operation's reader. */
    MirTy given[LOWER_MAX_ARGS];
    if (call->arg_count > LOWER_MAX_ARGS) return fn_fail_val(fn, "an interface operation takes too many arguments");
    for (uint32_t at = 0; at < call->arg_count; at++) given[at] = fn_val_ty(fn, args[at]);
    const uint32_t reader = lower_operation_reader(fn->cx, fn_val_ty(fn, args[0]), index, place == MS_PLACE_NULLABLE, given, call->arg_count, ret);
    return reader == MIR_NONE ? fn_fail_val(fn, "an interface operation's reader could not be built") : mir_b_call(&fn->b, reader, args, call->arg_count);
  }
  const MirValue result = fn_emit(fn, MOP_Call, args, call->arg_count, (MirImm){.tag = MI_METHOD, .a = data->id, .b = index}, declared);
  return declared == ret ? result : fn_view_as_plain(fn, result, ret);
}

static MirValue construct(LowerFn *fn, const MsExpr *expr, const MsCall *call, const MirValue *args, MirTy ty) {
  const MirTyData *data = fn_ty_data(fn, ty);
  MirTy list_elem = MIR_NONE;
  if (mir_ty_is_list(fn->cx->module, ty, &list_elem)) {
    MirValue cap = MIR_NONE;
    if (call->arg_count == 1 && fn_ty_data(fn, fn_val_ty(fn, args[0]))->is_opt) {
      const MirValue asked = mir_b_opt_get(&fn->b, args[0], MIR_UINT64);
      const MirValue limit = mir_b_emit0(&fn->b, MOP_Const, (MirImm){.tag = MI_INT, .i = (int64_t)1 << 27}, MIR_UINT64);
      const MirValue capped = mir_b_select(&fn->b, mir_b_icmp(&fn->b, MCC_UGT, asked, limit), limit, asked);
      cap = mir_b_select(&fn->b, mir_b_opt_is_some(&fn->b, args[0]), mir_b_emit1(&fn->b, MOP_Conv, capped, mir_imm_none(), MIR_INT), mir_b_iconst(&fn->b, 0));
    }
    return fn_build_list_new(fn, ty, list_elem, cap);
  }
  const MsExpr *written = expr->u.call.args.len == 1 ? expr->u.call.args.ptr[0].value : NULL;
  const bool empty_list = written != NULL && written->kind == MS_E_LIST && written->u.list.len == 0;
  const bool is_bytes = data->kind == MK_TYPE && fn->cx->module->type_defs.ptr[data->id].bytes;
  if (is_bytes && call->arg_count == 0 && written != NULL && !empty_list) {
    const MirValue values = fn_expr(fn, written, LW_BORROW);
    if (values == MIR_NONE) return MIR_NONE;
    const MirValue slot = mir_b_slot(&fn->b, ty);
    MirTy v_elem = MIR_NONE;
    (void)fn_rt_cstr2(fn, mir_ty_is_list(fn->cx->module, fn_val_ty(fn, values), &v_elem) && v_elem == MIR_UINT8 ? "msrt_bytes_copy" : "msrt_bytes_from_ints", values, slot, MIR_VOID);
    return fn_take(fn, slot, ty);
  }
  if (is_bytes && call->arg_count == 0) {
    const MirTy buf_ty = fn->cx->module->type_defs.ptr[data->id].fields[0].ty;
    const MirTyData *bd = fn_ty_data(fn, buf_ty);
    const MirTypeDef *bdef = &fn->cx->module->type_defs.ptr[bd->id];
    const MirValue z[3] = {mir_b_opt_none(&fn->b, bdef->fields[0].ty),
                           mir_b_emit0(&fn->b, MOP_Const, mir_imm_int(0), bdef->fields[1].ty),
                           mir_b_emit0(&fn->b, MOP_Const, mir_imm_int(0), bdef->fields[2].ty)};
    const MirValue buf = fn_emit(fn, MOP_TypeNew, z, 3, mir_imm_type(bd->id), buf_ty);
    return fn_emit1(fn, MOP_TypeNew, buf, mir_imm_type(data->id), ty);
  }
  if (mir_ty_is_map_or_set(fn->cx->module, ty) && data->nargs == 1 && written != NULL && !empty_list) {
    const MirValue values = call->arg_count == 1 ? args[0] : fn_expr(fn, written, LW_BORROW);
    return values == MIR_NONE ? MIR_NONE : fn_set_from_list(fn, values, ty);
  }
  if (mir_ty_is_map_or_set(fn->cx->module, ty)) return fn_empty_map(fn, ty);
  if (data->kind != MK_TYPE) {
    return fn_fail_val(fn, "a value of this type cannot be built by its name yet (MIR kind %d, %u arguments, first source %d)",
                       (int)data->kind, call->arg_count, call->arg_count > 0 ? (int)call->args[0].source : -1);
  }
  return fn->cx->module->type_defs.ptr[data->id].c_union ? fn_c_union_new(fn, call, args, ty)
                                                        : fn_emit(fn, MOP_TypeNew, args, call->arg_count, mir_imm_type(data->id), ty);
}

static bool callee_is_operation(LowerFn *fn, const MsExpr *expr, const MsCall *call) {
  const MsExpr *callee = fn_call_callee(expr);
  if (callee->kind == MS_E_MEMBER) {
    const MsRef *left = ms_facts_ref(fn->facts, callee->u.member.left->id);
    if (left == NULL || left->kind != MS_REF_MODULE) return true;
  }
  const MsSymbolId id = fn_symbol_at(fn->cx, call->callee.decl);
  return id == 0 || fn->cx->program->symbols.ptr[id].native != MS_NATIVE_EXTERN;
}

static bool is_bodiless_function(LowerFn *fn, const MsCall *call) {
  const MsSymbolId id = fn_symbol_at(fn->cx, call->callee.decl);
  const MsSymbol *sym = id == 0 ? NULL : &fn->cx->program->symbols.ptr[id];
  return sym != NULL && sym->decl != NULL && sym->decl->kind == MS_D_FN && sym->decl->u.fn.bodiless &&
         call->callee.decl.module >= fn->cx->program->user_modules;
}

static MirValue construct_self(LowerFn *fn, const MsExpr *expr) {
  MsTy member = MS_TY_NONE;
  for (size_t at = 0; at < fn->subst.count; at++) {
    if (lower_name_is(fn->cx, ms_ty_row(&fn->cx->program->types, fn->subst.vars[at])->name, "Self")) member = fn->subst.args[at];
  }
  const MirTy ty = member == MS_TY_NONE ? MIR_NONE : fn_type(fn, member);
  const MirTyData *data = ty == MIR_NONE ? NULL : fn_ty_data(fn, ty);
  const MirTypeDef *def = data == NULL || data->kind != MK_TYPE ? NULL : &fn->cx->module->type_defs.ptr[data->id];
  const size_t written = expr->u.call.args.len;
  if (def == NULL || def->nfields == 0 || written != def->nfields) return fn_fail_val(fn, "`Self(...)` needs a record type that every argument fills");
  MirValue *values = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, def->nfields);
  bool *filled = MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, bool, def->nfields);
  for (size_t at = 0; at < written; at++) {
    const MsArg *arg = &expr->u.call.args.ptr[at];
    size_t field = at;
    for (size_t i = 0; arg->has_name && i < def->nfields; i++) {
      if (ms_span_equal(ms_names_span(fn->cx->program->names, arg->name), ms_names_span(&fn->cx->module->names, def->fields[i].name))) field = i;
    }
    if (filled[field]) return fn_fail_val(fn, "`Self(...)` fills a field twice");
    filled[field] = true;
    values[field] = fn_expr(fn, arg->value, LW_MOVE);
    if (values[field] == MIR_NONE) return MIR_NONE;
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  return fn_emit(fn, MOP_TypeNew, values, def->nfields, mir_imm_type(data->id), ty);
}

typedef struct CallBufs { MirValue *args, *held; VarSlot *slots; } CallBufs;

static MirValue call_body(LowerFn *fn, const MsExpr *expr, CallBufs *bufs) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee_expr = fn_call_callee(expr);
  MirValue c_ans = MIR_NONE;
  if (call == NULL && callee_expr->kind == MS_E_MEMBER && fn_c_array_call(fn, expr, callee_expr, &c_ans)) return c_ans;
  if (call == NULL && callee_expr->kind == MS_E_NAME && lower_name_is(fn->cx, callee_expr->u.sym, "Self")) return construct_self(fn, expr);
  const bool named = callee_expr->kind == MS_E_NAME;
  const bool value_callee = call == NULL || call->callee.kind == MS_REF_NONE || call->callee.kind == MS_REF_FIELD ||
                            (named && (call->callee.kind == MS_REF_PARAM || call->callee.kind == MS_REF_LOCAL));
  if (value_callee && (named || call != NULL)) {
    return fn_is_c_function_pointer(fn, callee_expr)
               ? fn_call_c_function_pointer(fn, expr)
               : fn_call_value(fn, expr, call != NULL && named && call->callee.kind != MS_REF_NONE ? &call->callee : NULL);
  }
  if (call == NULL) return fn_fail_val(fn, "the checker recorded no usable call at %u:%u (node %u, %u calls)", expr->pos.line, expr->pos.column, expr->id, (unsigned)fn->facts->calls.len);
  const MsSymbolId decl_sym = call->callee.kind == MS_REF_FUNCTION ? fn_symbol_at(fn->cx, call->callee.decl) : 0;
  const bool is_c = decl_sym != 0 && fn_is_c_function(fn, decl_sym);
  if (is_c && is_bodiless_function(fn, call) && lower_name_is(fn->cx, fn->cx->program->symbols.ptr[decl_sym].name, "c_fn")) {
    return fn_c_callback_address(fn, expr);
  }
  LowerTarget target;
  const bool source = (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_METHOD) && fn_callee_target(fn, call, &target);
  const bool disp = call->callee.kind == MS_REF_OPERATION && callee_expr->kind == MS_E_MEMBER && fn_ty_data(fn, fn_type(fn, fn_read_type(fn, callee_expr->u.member.left)))->kind == MK_IFACE;
  bool recv_var = source && call->callee.kind == MS_REF_METHOD && (target.receiver_flags & MS_PARAM_VAR) != 0;
  if (!recv_var && !disp && call->callee.kind == MS_REF_OPERATION && callee_expr->kind == MS_E_MEMBER) {
    const MsTy recv = ms_ty_unref(&fn->cx->program->types, fn_subst(fn, fn_read_type(fn, callee_expr->u.member.left)));
    const MsMethodEntry *op_entry = lower_resolve_operation(fn->cx, recv, operation_member_name(fn, recv, callee_expr->u.member.name));
    recv_var = op_entry != NULL && op_entry->source->mutating;
  }
  const bool c_fn = is_c && is_bodiless_function(fn, call);
  const bool rt = !source && !c_fn && (call->callee.kind == MS_REF_FUNCTION || call->callee.kind == MS_REF_NATIVE) && !callee_is_operation(fn, expr, call);
  uint32_t nslots = 0;
  const uint32_t cwb_mark = fn->nc_writebacks;
  if (!lower_args(fn, expr, call, bufs->args, (source && !c_fn) || disp || rt || recv_var ? bufs->slots : NULL, &nslots, recv_var, !source, bufs->held)) {
    return fn->nc_writebacks = cwb_mark, MIR_NONE;
  }
  const MirTy ret = fn_node_ty(fn, expr->id);
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  if (call->callee.kind == MS_REF_TYPE) return construct(fn, expr, call, bufs->args, ret);
  if (call->callee.kind == MS_REF_OPERATION) {
    const MirValue ans = call_operation(fn, expr, call, bufs->args, ret);
    return fn_var_slots_back(fn, bufs->slots, nslots) ? ans : MIR_NONE;
  }
  if (call->callee.kind == MS_REF_CASE) {
    const MirTyData *d = fn_ty_data(fn, ret);
    return d->kind == MK_ALT ? fn_emit(fn, MOP_AltNew, bufs->args, call->arg_count, mir_imm_case(d->id, call->callee.index), ret)
                             : fn_fail_val(fn, "a case is built into an alternative");
  }
  if (call->callee.kind == MS_REF_NATIVE && callee_is_operation(fn, expr, call)) return fn_native_call(fn, expr, call, bufs->args, ret);
  if (call->callee.kind == MS_REF_FUNCTION && is_bodiless_function(fn, call)) return fn_builtin_call(fn, expr, call, bufs->args, ret);
  if (!source) {
    const MirValue ans = fn_extern_call(fn, expr, call, bufs->args, ret);
    return fn_c_writebacks_finish(fn, cwb_mark) && fn_var_slots_back(fn, bufs->slots, nslots) ? ans : MIR_NONE;
  }
  const uint32_t func = fn_target_instance(fn, expr, call, &target);
  if (func == MIR_NONE || !fn_adapt_function_args(fn, func, call, bufs->args)) return MIR_NONE;
  const MirTyData *rd = call->callee.kind == MS_REF_METHOD && call->arg_count == 1 && ret == fn_val_ty(fn, bufs->args[0]) ? fn_ty_data(fn, ret) : NULL;
  if (rd != NULL && rd->kind == MK_TYPE && fn->cx->module->type_defs.ptr[rd->id].clone_fn1 == func + 1 &&
      fn->b.func.name != fn->cx->module->funcs.ptr[func].name) {
    const MirValue cloned = fn_clone(fn, bufs->args[0], ret);
    fn_own_result(fn, cloned);
    return fn_var_slots_back(fn, bufs->slots, nslots) ? cloned : MIR_NONE;
  }
  MirValue result = mir_b_call(&fn->b, func, bufs->args, call->arg_count);
  fn_own_result(fn, result);
  result = fn_view_as_plain(fn, result, ret);
  return fn_var_slots_back(fn, bufs->slots, nslots) ? result : MIR_NONE;
}

static MirValue call_expr(LowerFn *fn, const MsExpr *expr) {
  const MsExpr *callee = expr->u.call.callee;
  if (callee->kind == MS_E_APPLY && callee->u.apply.types.len == 1 && callee->u.apply.types.ptr[0]->kind == MS_TYPE_ARRAY) return fn_array_fill(fn, expr);
  const MsCall *found = ms_facts_call(fn->facts, expr->id);
  const uint32_t count = found != NULL && found->arg_count > LOWER_MAX_ARGS ? found->arg_count : LOWER_MAX_ARGS;
  MirValue args_s[LOWER_MAX_ARGS], held_s[LOWER_MAX_ARGS];
  VarSlot slots_s[LOWER_MAX_ARGS];
  const bool big = count > LOWER_MAX_ARGS;
  CallBufs bufs = {big ? MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count) : args_s,
                   big ? MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, MirValue, count) : held_s,
                   big ? MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, VarSlot, count) : slots_s};
  for (uint32_t at = 0; at < count; at++) bufs.held[at] = MIR_NONE;
  const uint32_t lent = fn->nwritebacks;
  const bool exits = found != NULL && call_default_tries(fn, found);
  DefaultExit exit = {.keep = fn->nopen};
  const DefaultExit *saved_call = fn->call_exit, *saved_default = fn->default_exit;
  fn->call_exit = NULL;
  MirValue joined = MIR_NONE;
  if (exits) {
    exit.ret = fn_node_ty(fn, expr->id);
    exit.join = mir_b_new_block(&fn->b);
    joined = mir_b_add_block_param(&fn->b, exit.join, exit.ret, MM_MOVE);
    (void)fn_scope_begin(fn);
    fn->call_exit = &exit;
  }
  fn->receiver_slot = MIR_NONE;
  MirValue result = call_body(fn, expr, &bufs);
  fn->receiver_slot = MIR_NONE;
  fn->call_exit = saved_call;
  fn->default_exit = saved_default;
  fn->nwritebacks = lent;
  for (uint32_t at = 0; at < count; at++) if (bufs.held[at] != MIR_NONE) { fn_unwind_site(fn, result); break; }
  for (uint32_t at = 0; at < count && !fn->terminated; at++) if (bufs.held[at] != MIR_NONE) mir_b_disown(&fn->b, bufs.held[at]);
  if (!exits) return result;
  if (result == MIR_NONE || fn->terminated || fn->failed) return MIR_NONE;
  if (fn_val_ty(fn, result) != exit.ret) return fn_fail_val(fn, "a call whose default uses `?` must return a Result");
  fn_disown_if_drop(fn, result);
  fn_scope_unwind(fn, exit.keep);
  mir_b_br(&fn->b, exit.join, &result, 1);
  mir_b_enter(&fn->b, exit.join);
  fn_scope_pop(fn);
  fn_own_if_drop(fn, joined);
  return joined;
}

bool fn_call_never(const LowerFn *fn, const MsExpr *expr) { return ms_own_call_never(fn->cx->program, fn->facts, expr); }

MirValue fn_call(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  (void)want;
  const MirValue result = call_expr(fn, expr);
  if (!fn->failed && !fn->terminated && fn_call_never(fn, expr)) {
    fn_unwind_exit(fn);
    mir_b_enter(&fn->b, mir_b_new_block(&fn->b));
    fn->terminated = true;
  }
  return result;
}
