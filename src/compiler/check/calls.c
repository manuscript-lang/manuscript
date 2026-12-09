/* compiler/check/calls.c: typing a call and recording its fact. */
#include "compiler/check/body.h"
#include "compiler/check/check_internal.h"
#include "compiler/check/methods.h"
#include "compiler/syntax/parse.h"
#include "compiler/syntax/walk.h"

static bool has_var(const Target *target, MsTy ty) {
  for (size_t at = 0; at < target->vars.len; at++) if (target->vars.ptr[at] == ty) return true;
  return false;
}

static void fill_known(const Target *target, const MsTy *bound, const MsTy *hint, MsTy known[16]) {
  for (size_t at = 0; at < target->vars.len && at < 16; at++) {
    known[at] = bound[at] != MS_TY_NONE ? bound[at] : hint[at];
  }
}

static bool param_index(const Body *body, const Target *target, MsName name, size_t *index) {
  for (size_t at = 0; at < ms_ty_param_count(&body->program->types, target->sig); at++) {
    if (target_param_name(body, target, at) == name) { *index = at; return true; }
  }
  return false;
}

static void match_args(const Body *body, const Target *target, const MsExpr *call, Matched *matched) {
  const MsTyTable *types = &body->program->types;
  const size_t nparams = ms_ty_param_count(types, target->sig);
  size_t cursor = 0;
  for (uint32_t at = 0; at < call->u.call.args.len; at++) {
    const MsArg *arg = &call->u.call.args.ptr[at];
    size_t index = 0;
    if (arg->has_name) {
      const bool found = param_index(body, target, arg->name, &index) && !target_positional(body, target, index);
      matched->state[at] = !found ? ARG_UNKNOWN : matched->slot[index] >= 0 ? ARG_DUPLICATE : ARG_MATCHED;
      if (matched->state[at] == ARG_MATCHED) matched->slot[index] = (int32_t)at;
      continue;
    }
    while (cursor < nparams && matched->slot[cursor] >= 0) cursor++;
    if (target->nominal != MS_TY_NONE && ms_ty_is(types, target->nominal, MS_BUILTIN_List)) cursor = nparams;
    matched->state[at] = cursor < nparams ? ARG_MATCHED : ARG_EXTRA;
    if (cursor < nparams) matched->slot[cursor] = (int32_t)at;
  }
}

static bool unapplied(const Body *body, MsTy ty) {
  const MsTyTable *types = &body->program->types;
  if (ty == MS_TY_NONE || ms_ty_arg_count(types, ty) == 0) return false;
  const uint32_t at = ms_ty_row(types, ty)->def;
  const MsDef *def = at == 0 ? NULL : ms_defs_get(&body->program->defs, at);
  if (def == NULL || def->variables.len != ms_ty_arg_count(types, ty)) return false;
  for (size_t i = 0; i < def->variables.len; i++) if (ms_ty_args(types, ty)[i] != def->variables.ptr[i]) return false;
  return true;
}

static MsTy expected_param(Body *body, const Target *target, MsTy param, const MsTy *bound) {
  size_t known = 0;
  MsTy vars[16], args[16];
  for (size_t i = 0; i < target->vars.len && i < 16; i++) {
    if (bound[i] != MS_TY_NONE) { vars[known] = target->vars.ptr[i]; args[known++] = bound[i]; }
  }
  return known == 0 ? param : ms_ty_subst(&body->program->types, param, vars, args, known);
}

static void result_hint(Body *body, const Target *target, MsTy expected, MsTy *hint) {
  const MsTyTable *types = &body->program->types;
  const size_t count = target->vars.len;
  const MsTy result = target->sig == MS_TY_NONE ? MS_TY_NONE : ms_ty_result(types, target->sig);
  const MsTy inner = expected != MS_TY_NONE ? ms_ty_unwrap_nullable(types, expected) : MS_TY_NONE;
  if (inner != MS_TY_NONE && result != MS_TY_NONE && !ms_ty_is(types, result, MS_BUILTIN_Nullable)) expected = inner;
  if (body->c_call_arg && expected != MS_TY_NONE && body_is_raw_ptr(types, expected) &&
      ms_ty_is(types, ms_ty_args(types, expected)[0], MS_BUILTIN_Void)) return;
  if (expected == MS_TY_NONE || ms_ty_is_invalid(types, expected) || count == 0 || count > 16 || result == MS_TY_NONE ||
      !ms_ty_has_variable(types, result) || body_has_foreign_variable(body, expected)) return;
  MsTy trial[16] = {0};
  if (ms_check_unify(types, result, expected, target->vars.ptr, count, trial)) {
    for (size_t i = 0; i < count; i++) hint[i] = trial[i];
  }
}

static bool mentions_vars(const MsTyTable *types, MsTy ty, const MsTyList *vars) {
  if (!ms_ty_has_variable(types, ty)) return false;
  for (size_t i = 0; i < vars->len; i++) if (vars->ptr[i] == ty) return true;
  for (size_t i = 0; i < ms_ty_arg_count(types, ty); i++) if (mentions_vars(types, ms_ty_args(types, ty)[i], vars)) return true;
  for (size_t i = 0; i < ms_ty_param_count(types, ty); i++) if (mentions_vars(types, ms_ty_params(types, ty)[i].ty, vars)) return true;
  return ms_ty_kind(types, ty) == MS_TY_FUNCTION && mentions_vars(types, ms_ty_result(types, ty), vars);
}

static MsTy with_context_modes(Body *body, MsTy param, MsTy arg) {
  const MsTyTable *types = &body->program->types;
  if (arg == MS_TY_NONE || param == MS_TY_NONE || ms_ty_kind(types, arg) != MS_TY_FUNCTION ||
      ms_ty_kind(types, param) != MS_TY_FUNCTION || ms_ty_param_count(types, arg) != ms_ty_param_count(types, param)) return arg;
  MsTyParamList params = {0};
  const uint8_t modes = MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD;
  for (size_t i = 0; i < ms_ty_param_count(types, arg); i++) {
    MsTyParam entry = ms_ty_params(types, arg)[i];
    entry.flags = (uint8_t)((entry.flags & ~modes) | (ms_ty_params(types, param)[i].flags & modes));
    ms_ty_param_list_push(&params, entry);
  }
  const MsTy adapted = body_call_function_type(body, &params, ms_ty_result(types, arg), ms_ty_result_ref(types, arg));
  ms_ty_param_list_free(&params);
  return adapted;
}

static bool is_empty_literal(const MsExpr *expr) {
  return (expr->kind == MS_E_LIST && expr->u.list.len == 0) || (expr->kind == MS_E_MAP && expr->u.map.len == 0);
}

static bool report_callback_arity(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual) {
  const MsTyTable *types = &body->program->types;
  if (ms_ty_kind(types, param) != MS_TY_FUNCTION || ms_ty_kind(types, actual) != MS_TY_FUNCTION ||
      !mentions_vars(types, param, &target->vars) || ms_ty_param_count(types, param) == ms_ty_param_count(types, actual)) return false;
  if (!body->quiet) {
    const size_t have = ms_ty_param_count(types, actual), want = ms_ty_param_count(types, param);
    MsStrBuild text = ms_strbuild_new();
    ms_strbuild_printf(&text, "callback mismatch: the function takes %zu parameter%s but this position expects %zu; "
                              "pass a function with %zu parameter%s, or wrap it in a closure that supplies the rest",
                       have, have == 1 ? "" : "s", want, want, want == 1 ? "" : "s");
    ms_check_report(body->program, body->module, value->pos, MS_CODE(3000, 18), ms_strbuild_finish(&text));
  }
  return true;
}

static bool head_differs(const MsTyTable *types, MsTy pattern, MsTy actual) {
  if (ms_ty_kind(types, pattern) == MS_TY_VARIABLE || ms_ty_kind(types, pattern) == MS_TY_CONTRACT ||
      actual == MS_TY_NONE || ms_ty_is_invalid(types, actual) || ms_ty_kind(types, actual) == MS_TY_VARIABLE) return false;
  const MsTyRow *want = ms_ty_row(types, pattern), *have = ms_ty_row(types, actual);
  return want->kind != have->kind || want->id != have->id;
}

static bool report_shape_mismatch(Body *body, const Target *target, const MsExpr *value, MsTy param, MsTy actual) {
  const MsTyTable *types = &body->program->types;
  if (!mentions_vars(types, param, &target->vars) || body_is_none_name(body, value) || ms_ty_has_invalid(types, actual)) return false;
  const bool is_pfn = ms_ty_kind(types, param) == MS_TY_FUNCTION, is_afn = ms_ty_kind(types, actual) == MS_TY_FUNCTION;
  const bool fn_res = is_pfn && is_afn && ms_ty_param_count(types, param) == ms_ty_param_count(types, actual) &&
                      ms_ty_is(types, ms_ty_result(types, param), MS_BUILTIN_Result) &&
                      head_differs(types, ms_ty_result(types, param), ms_ty_result(types, actual));
  const bool bad_shape = !fn_res && !is_pfn && !ms_ty_is(types, param, MS_BUILTIN_Nullable) &&
                         head_differs(types, param, actual) && !is_afn;
  if (!fn_res && !bad_shape) return false;
  if (!body->quiet) {
    if (fn_res) {
      const MsTy wanted = ms_ty_result(types, param);
      ms_check_reportf(body->program, body->module, value->pos, MS_CODE(3000, 18),
                       "the callback returns %T, but this parameter needs a function returning %T%s",
                       ms_ty_result(types, actual), wanted,
                       ms_ty_is(types, wanted, MS_BUILTIN_Result)
                           ? "; a Result-returning callback reports failure as a value, so wrap the value in ok(...), e.g. () => ok(value)"
                           : "");
    } else {
      ms_check_reportf(body->program, body->module, value->pos, MS_CODE(3001, 1),
                       "expected %T, found %T; the argument must be a %T, and the type variables are inferred from it",
                       param, actual, param);
    }
    const MsExpr *res = value->kind == MS_E_LAMBDA && value->u.lambda.body.len == 1 &&
                                (value->u.lambda.body.ptr[0]->kind == MS_S_CALL || value->u.lambda.body.ptr[0]->kind == MS_S_RETURN)
                            ? value->u.lambda.body.ptr[0]->u.expr : NULL;
    const MsSpan source = body->program->modules.ptr[body->module].source;
    const MsPos from = res != NULL ? ms_expr_start(res) : (MsPos){0};
    if (res != NULL && is_pfn && ms_ty_is(types, ms_ty_result(types, param), MS_BUILTIN_Result) &&
        res->end.offset > from.offset && res->end.offset <= source.len) {
      MsStrBuild fix = ms_strbuild_new();
      ms_check_appendf(body->program, &fix, "ok(%S)", ms_span_of(source.ptr + from.offset, res->end.offset - from.offset));
      ms_check_attach_fix(body->program, from, res->end, ms_strbuild_finish(&fix));
    }
  }
  return true;
}

static MsTy hint_for(const Target *target, MsTy variable, const MsTy *hint) {
  for (size_t at = 0; at < target->vars.len && at < 16; at++) if (target->vars.ptr[at] == variable) return hint[at];
  return MS_TY_NONE;
}

static bool function_params_open(Body *body, const Target *target, MsTy param, const MsTy *bound) {
  const MsTyTable *types = &body->program->types;
  const MsTy unwrapped = ms_ty_unwrap_nullable(types, param);
  if (unwrapped != MS_TY_NONE) param = unwrapped;
  if (ms_ty_kind(types, param) != MS_TY_FUNCTION) return false;
  const MsTy known = expected_param(body, target, param, bound);
  for (size_t at = 0; at < ms_ty_param_count(types, known); at++) {
    if (mentions_vars(types, ms_ty_params(types, known)[at].ty, &target->vars)) return true;
  }
  return false;
}

static bool subscript_store(const Body *body, const MsExpr *call, const Target *target) {
  const MsExpr *callee = call->u.call.callee;
  return callee->kind == MS_E_MEMBER && target->receiver != NULL &&
         ms_span_is_text(ms_names_span(body->program->names, callee->u.member.name), MS_INDEX_SET) &&
         !ms_ty_is(&body->program->types, ms_facts_type(body->facts, target->receiver->id), MS_BUILTIN_Map);
}

static bool adopts_late(const Target *target, MsTy param, const MsExpr *value) {
  if (value->kind == MS_E_UNARY && value->op == MS_U_NEG) value = value->u.bin.left;
  return value->kind == MS_E_NUMBER && has_var(target, param);
}

static void type_args(Body *body, const Target *target, const MsExpr *call, const Matched *matched, MsTy *arg_tys,
                      MsTy *bound, const MsTy *hint) {
  const MsTyTable *types = &body->program->types;
  const size_t nargs = call->u.call.args.len;
  bool *const typed = MS_ARENA_NEW_ARRAY(&body->program->arena, bool, nargs + 1 + matched->count + 1);
  bool *const waited = typed + nargs + 1;
  bool has_lambda = false;
  for (size_t at = 0; at < nargs; at++) {
    has_lambda = has_lambda || call->u.call.args.ptr[at].value->kind == MS_E_LAMBDA;
    for (size_t slot = 0; slot < matched->count && !has_lambda; slot++) {
      has_lambda = matched->slot[slot] == (int32_t)at &&
                   adopts_late(target, ms_ty_params(types, target->sig)[slot].ty, call->u.call.args.ptr[at].value);
    }
  }
  const size_t rounds = has_lambda ? nargs * (nargs + 1) : nargs;
  for (size_t round = 0; round < rounds; round++) {
    const size_t written = round % nargs, pass = round / nargs;
    size_t index = 0;
    while (index < matched->count && matched->slot[index] != (int32_t)written) index++;
    if (index == matched->count) continue;
    const MsTy param = ms_ty_params(types, target->sig)[index].ty;
    const MsArg *arg = &call->u.call.args.ptr[matched->slot[index]];
    const bool lambda = arg->value->kind == MS_E_LAMBDA;
    if ((lambda || adopts_late(target, param, arg->value)) != (pass >= 1) || typed[written]) continue;
    if (lambda && pass < nargs && function_params_open(body, target, param, bound)) continue;
    typed[written] = true;
    const Context ctx = {.target = target, .index = index};
    MsTy wanted = expected_param(body, target, param, bound);
    if (adopts_late(target, param, arg->value)) {
      const MsTy inner = ms_ty_unwrap_nullable(types, wanted);
      const MsBuiltin fixed = ms_ty_builtin(types, inner != MS_TY_NONE ? inner : wanted);
      wanted = ms_builtin_is_int(fixed) || ms_builtin_is_float(fixed) ? wanted : param;
    }
    bool open = mentions_vars(types, wanted, &target->vars), by_hint = false;
    if (open && (!has_var(target, wanted) ||
                 (target->constructor && ms_ty_is(types, ms_ty_result(types, target->sig), MS_BUILTIN_Result) &&
                  hint_for(target, wanted, hint) != MS_TY_NONE))) {
      MsTy known[16] = {0};
      fill_known(target, bound, hint, known);
      wanted = expected_param(body, target, param, known);
      open = mentions_vars(types, wanted, &target->vars);
      by_hint = !open && ms_ty_kind(types, wanted) == MS_TY_FUNCTION && arg->value->kind == MS_E_NAME;
    }
    const bool lit_or_bare = arg->value->kind == MS_E_LIST || arg->value->kind == MS_E_MAP || has_var(target, wanted);
    const bool quiet_before = body->quiet, defer_before = body->defer_uninferred, c_call_before = body->c_call_arg;
    const uint32_t uninferred = body->uninferred;
    const MsExpr *c_ptr_before = body->c_ptr_arg;
    body->quiet = quiet_before || (open && is_empty_literal(arg->value));
    body->defer_uninferred = open;
    body->c_call_arg = body_is_c_call(body, target->ref, target->c_fn);
    body->c_ptr_arg = body_c_ptr_arg_root(body, target->ref, arg->value, target->c_fn);
    const bool position = !open && !by_hint && written == 0 && subscript_store(body, call, target) &&
                          ms_ty_is(types, wanted, MS_BUILTIN_Int);
    arg_tys[index] = position ? body_subscript(body, arg->value)
                     : open || by_hint ? body_expr(body, arg->value, lit_or_bare ? MS_TY_NONE : wanted)
                                       : body_expect(body, arg->value, wanted, ctx);
    body->c_ptr_arg = c_ptr_before; body->c_call_arg = c_call_before;
    body->quiet = quiet_before; body->defer_uninferred = defer_before;
    waited[index] = body->uninferred != uninferred;
    if (by_hint && arg_tys[index] != MS_TY_NONE && ms_ty_kind(types, arg_tys[index]) == MS_TY_FUNCTION &&
        ms_ty_param_count(types, arg_tys[index]) == ms_ty_param_count(types, wanted)) {
      body_check_assignable(body, arg->value, arg_tys[index], wanted, ctx);
    }
    arg_tys[index] = with_context_modes(body, param, unapplied(body, arg_tys[index]) ? MS_TY_NONE : arg_tys[index]);
    const bool echoes = open && arg_tys[index] == wanted;
    if (target->vars.len != 0 && target->vars.len <= 16 && arg_tys[index] != MS_TY_NONE && !echoes &&
        !body_is_none_name(body, arg->value) &&
        !(ms_ty_kind(types, arg_tys[index]) == MS_TY_FUNCTION && unapplied(body, ms_ty_result(types, arg_tys[index]))) &&
        !report_callback_arity(body, target, arg->value, param, arg_tys[index])) {
      if (!ms_check_unify(types, param, arg_tys[index], target->vars.ptr, target->vars.len, bound)) {
        (void)report_shape_mismatch(body, target, arg->value, param, arg_tys[index]);
      }
    }
  }
  for (size_t index = 0; index < matched->count; index++) {
    if (matched->slot[index] < 0) continue;
    const MsTy param = ms_ty_params(types, target->sig)[index].ty;
    if (!mentions_vars(types, param, &target->vars)) continue;
    const MsExpr *value = call->u.call.args.ptr[matched->slot[index]].value;
    MsTy known[16] = {0};
    fill_known(target, bound, hint, known);
    const MsTy final = expected_param(body, target, param, known);
    if (is_empty_literal(value) && mentions_vars(types, final, &target->vars) && !body->quiet) {
      body_report_empty_literal(body, value);
    }
    if (arg_tys[index] == final && mentions_vars(types, final, &target->vars) && value->kind == MS_E_MEMBER) {
      body_report_uninferred_case(body, value, final);
    }
    if (waited[index] && mentions_vars(types, final, &target->vars)) {
      arg_tys[index] = body_expr(body, value, MS_TY_NONE);
      continue;
    }
    if ((arg_tys[index] == MS_TY_NONE || body_has_foreign_variable(body, arg_tys[index])) &&
        !mentions_vars(types, final, &target->vars)) {
      const bool quiet = body->quiet;
      body->quiet = true;
      const MsTy again = body_expr(body, value, final);
      body->quiet = quiet;
      if (again != MS_TY_NONE) arg_tys[index] = again;
    }
    if (arg_tys[index] != MS_TY_NONE && ms_ty_kind(types, final) == MS_TY_FUNCTION &&
        ms_ty_kind(types, arg_tys[index]) == MS_TY_FUNCTION &&
        ms_ty_param_count(types, final) != ms_ty_param_count(types, arg_tys[index]) &&
        !mentions_vars(types, final, &target->vars)) {
      body_check_assignable(body, value, arg_tys[index], final, (Context){.target = target, .index = index});
    } else if (arg_tys[index] != MS_TY_NONE) {
      body_convert(body, value, arg_tys[index], final);
    }
  }
}

static bool written_var(const MsTyTable *types, const MsExpr *value, MsTy given, size_t at) {
  return value->kind == MS_E_LAMBDA ? (at < value->u.lambda.params.len && value->u.lambda.params.ptr[at]->is_mutable)
                                    : (ms_ty_params(types, given)[at].flags & MS_PARAM_VAR) != 0;
}

static MsCallArg *build_args(Body *body, const Target *target, const MsExpr *call, const Matched *matched, uint32_t *count) {
  const MsTyTable *types = &body->program->types;
  const size_t offset = target->receiver != NULL ? 1 : 0;
  MsCallArg *args = MS_ARENA_NEW_ARRAY(&body->program->arena, MsCallArg, matched->count + offset);
  if (offset != 0) args[0] = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, target->receiver->id}, .flags = target->receiver_flags};
  for (size_t i = 0; offset != 0 && i < matched->count && (args[0].flags & MS_PARAM_VAR) == 0; i++) {
    const MsTy decl = ms_ty_params(types, target->sig)[i].ty, recv = ms_facts_type(body->facts, target->receiver->id);
    if (matched->slot[i] < 0 || recv == MS_TY_NONE || ms_ty_kind(types, decl) != MS_TY_FUNCTION) continue;
    const MsExpr *av = call->u.call.args.ptr[matched->slot[i]].value;
    const MsTy given = ms_facts_type(body->facts, av->id);
    for (size_t at = 0; given != MS_TY_NONE && ms_ty_kind(types, given) == MS_TY_FUNCTION &&
                        at < ms_ty_param_count(types, decl) && at < ms_ty_param_count(types, given); at++) {
      const MsTyParam *want = &ms_ty_params(types, decl)[at];
      for (size_t a = 0; (want->flags & MS_PARAM_VAR) != 0 && written_var(types, av, given, at) && a < ms_ty_arg_count(types, recv); a++) {
        if (ms_ty_args(types, recv)[a] == want->ty) args[0].flags |= MS_PARAM_VAR;
      }
    }
  }
  for (size_t i = 0; i < matched->count; i++) {
    const MsTyParam *param = &ms_ty_params(types, target->sig)[i];
    MsCallArg *out = &args[i + offset];
    out->flags = param->flags & (MS_PARAM_VAR | MS_PARAM_MOVE | MS_PARAM_HOLD);
    const MsExpr *def = target->ast != NULL && i < target->ast->len ? target->ast->ptr[i]->def : NULL;
    if (matched->slot[i] >= 0) {
      const MsArg *arg = &call->u.call.args.ptr[matched->slot[i]];
      *out = (MsCallArg){.source = MS_ARG_WRITTEN, .node = {body->module, arg->value->id},
                         .label = arg->has_name ? arg->name : 0, .flags = out->flags};
    } else if (def != NULL) {
      *out = (MsCallArg){.source = MS_ARG_DEFAULT, .node = {target->ast_module, def->id}, .flags = out->flags};
    } else {
      out->source = (param->flags & MS_PARAM_LIFTED) != 0 && ms_ty_is(types, param->ty, MS_BUILTIN_Error)
                        ? MS_ARG_MISSING_VALUE : MS_ARG_OMITTED;
    }
  }
  *count = (uint32_t)(matched->count + offset);
  return args;
}

static void settle_typed(Body *body, const Target *target, const MsTyList *args) {
  const MsTyTable *types = &body->program->types;
  MsTy from[16], to[16];
  size_t count = 0;
  for (size_t at = 0; at < target->vars.len && at < args->len && at < 16; at++) {
    if (!ms_ty_has_invalid(types, args->ptr[at]) && body_has_foreign_variable(body, target->vars.ptr[at])) {
      from[count] = target->vars.ptr[at];
      to[count++] = args->ptr[at];
    }
  }
  for (size_t at = target->journal; count != 0 && at < body->typed.len; at++) {
    const MsNode node = body->typed.ptr[at];
    const MsTy ty = body->facts->types[node];
    if (ty != MS_TY_NONE && ms_ty_has_variable(types, ty)) {
      body->facts->types[node] = ms_ty_subst(&body->program->types, ty, from, to, count);
    }
  }
  for (size_t at = target->calls_mark; count != 0 && at < body->facts->calls.len; at++) {
    MsCall *call = &body->facts->calls.ptr[at];
    call->callee_ty = ms_ty_subst(&body->program->types, call->callee_ty, from, to, count);
    if (call->type_arg_count != 0) {
      MsTy *fresh = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, call->type_arg_count);
      for (uint32_t i = 0; i < call->type_arg_count; i++) fresh[i] = ms_ty_subst(&body->program->types, call->type_args[i], from, to, count);
      call->type_args = fresh;
    }
  }
}

static MsTy finish_call(Body *body, const MsExpr *call, Target *target, const MsTy *arg_tys, const Matched *matched,
                        MsTy expected, size_t diagnostics_before) {
  MsInstance instance = {0};
  MsTy sig = target->sig, partial = MS_TY_NONE;
  bool instantiated = true;
  MsTyList typed = {0};
  const MsTy *written = arg_tys;
  if (body->program->diagnostics.len > diagnostics_before && body_only_callback_diagnostics(body->program, diagnostics_before)) {
    for (size_t i = 0; i < matched->count; i++) ms_ty_list_push(&typed, ms_ty_has_invalid(&body->program->types, arg_tys[i]) ? MS_TY_NONE : arg_tys[i]);
    arg_tys = typed.ptr;
  }
  if (target->vars.len != 0 && typed.len == 0) {
    bool bare = false;
    for (size_t i = 0; i < matched->count; i++) bare = bare || (matched->slot[i] >= 0 && body_is_none_name(body, call->u.call.args.ptr[matched->slot[i]].value));
    for (size_t i = 0; bare && i < matched->count; i++) {
      const bool none = matched->slot[i] >= 0 && body_is_none_name(body, call->u.call.args.ptr[matched->slot[i]].value);
      ms_ty_list_push(&typed, none ? MS_TY_NONE : arg_tys[i]);
    }
    if (bare) arg_tys = typed.ptr;
  }
  if (target->vars.len != 0) {
    size_t *order = MS_ARENA_NEW_ARRAY(&body->program->arena, size_t, matched->count + 1);
    size_t ordered = 0;
    for (int32_t slot = 0; ordered < matched->count && slot < (int32_t)call->u.call.args.len; slot++) {
      for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] == slot) order[ordered++] = i;
    }
    for (size_t i = 0; i < matched->count; i++) if (matched->slot[i] < 0) order[ordered++] = i;
    if (ms_check_instantiate(body->program, target->sig, target->vars.ptr, target->vars.len, target->name,
                             target->explicit_args.ptr, target->explicit_args.len, arg_tys, matched->count, order,
                             expected, &instance)) {
      if (target->outer_vars.len != 0) {
        for (size_t at = 0; at < instance.args.len; at++) {
          instance.args.ptr[at] = ms_ty_subst(&body->program->types, instance.args.ptr[at], target->outer_vars.ptr,
                                              target->outer_args.ptr, target->outer_vars.len);
        }
        instance.ty = ms_ty_subst(&body->program->types, target->sig, target->vars.ptr, instance.args.ptr, instance.args.len);
      }
      body_report_own_variables(body, call, target, &instance, diagnostics_before);
      sig = instance.ty;
      settle_typed(body, target, &instance.args);
      const MsTyTable *types = &body->program->types;
      for (size_t i = 0; i < matched->count; i++) {
        const MsTy param = ms_ty_params(types, sig)[i].ty;
        const MsExpr *value = matched->slot[i] >= 0 ? call->u.call.args.ptr[matched->slot[i]].value : NULL;
        if (value != NULL && unapplied(body, ms_facts_type(body->facts, value->id))) body_set_type(body, value->id, param);
        if (value != NULL && arg_tys[i] != MS_TY_NONE && ms_ty_unwrap_nullable(types, param) == arg_tys[i]) {
          body_convert(body, value, arg_tys[i], param);
        }
      }
    } else {
      instantiated = false;
      if (instance.conflict != SIZE_MAX) body_report_conflict(body, call, target, &instance, arg_tys, matched, diagnostics_before);
      else (void)body_report_inference_failure(body, call, target, &instance, written, matched, expected, diagnostics_before, &partial);
    }
  }
  MsCall fact = {.node = call->id, .callee = target->ref, .callee_ty = sig, .constructor = target->constructor};
  fact.args = build_args(body, target, call, matched, &fact.arg_count);
  if (instance.args.len != 0) {
    MsTy *copy = MS_ARENA_NEW_ARRAY(&body->program->arena, MsTy, instance.args.len);
    for (size_t i = 0; i < instance.args.len; i++) copy[i] = instance.args.ptr[i];
    fact.type_args = copy;
    fact.type_arg_count = (uint32_t)instance.args.len;
  }
  ms_facts_add_call(body->facts, &fact);
  const MsTy result = ms_ty_result(&body->program->types, sig);
  if (!target->c_fn) body_set_type(body, call->u.call.callee->id, sig);
  ms_instance_free(&instance);
  ms_ty_list_free(&typed);
  return instantiated ? result : partial;
}

static void append_callee_name(const Body *body, MsStrBuild *out, const MsExpr *callee) {
  if (callee->kind == MS_E_NAME) ms_strbuild_append(out, ms_names_span(body->program->names, callee->u.sym));
  else if (callee->kind == MS_E_MEMBER) {
    append_callee_name(body, out, callee->u.member.left);
    if (ms_strbuild_length(out) != 0) ms_strbuild_append_text(out, ".");
    ms_strbuild_append(out, ms_names_span(body->program->names, callee->u.member.name));
  } else if (callee->kind == MS_E_APPLY) append_callee_name(body, out, callee->u.apply.left);
}

MsTy body_call(Body *body, const MsExpr *expr, MsTy expected) {
  Target target = {0};
  MsTy result = MS_TY_NONE;
  const size_t diags_before = body->program->diagnostics.len;
  const MsExpr *callee = expr->u.call.callee;
  if (body_present_get(body, expr, &result) || body_c_array_call(body, expr, &result) || body_array_fill(body, expr, &result)) return result;
  target.name_text = ms_strbuild_new();
  append_callee_name(body, &target.name_text, callee);
  target.name = ms_strbuild_span(&target.name_text);
  target.nargs = expr->u.call.args.len;
  if (body_resolve_target(body, callee, expected, &target)) {
    if (body_report_optional_some(body, expr, &target)) { body_target_free(&target); return MS_TY_NONE; }
    body_extend_variadic(body, expr, &target);
    body_deny_opaque_build(body, expr, &target);
    body_reject_nullable_method(body, expr, &target);
    const size_t count = ms_ty_param_count(&body->program->types, target.sig);
    /* One zeroed block holds the call's five working arrays: per parameter the argument slot and type, per type
     * variable the bound and shown type, and per written argument its state. */
    _Static_assert(sizeof(MsTy) == sizeof(int32_t) && _Alignof(MsTy) == _Alignof(int32_t), "one block of 32-bit cells");
    const size_t per_param = count + 1, per_var = target.vars.len + 1;
    int32_t *cells = MS_ARENA_NEW_ARRAY(&body->program->arena, int32_t,
                                        2 * per_param + 2 * per_var + (expr->u.call.args.len + 1 + 3) / 4);
    Matched matched = {.slot = cells, .state = (uint8_t *)(cells + 2 * per_param + 2 * per_var), .count = count};
    MsTy *arg_tys = (MsTy *)(cells + per_param);
    MsTy *bound = (MsTy *)(cells + 2 * per_param);
    for (size_t i = 0; i < target.vars.len; i++) bound[i] = i < target.explicit_args.len ? target.explicit_args.ptr[i] : MS_TY_NONE;
    for (size_t i = 0; i < count; i++) matched.slot[i] = -1;
    match_args(body, &target, expr, &matched);
    MsTy hint[16] = {0};
    result_hint(body, &target, expected, hint);
    target.journal = body->typed.len;
    target.calls_mark = body->facts->calls.len;
    type_args(body, &target, expr, &matched, arg_tys, bound, hint);
    MsTy *shown = bound + per_var;
    for (size_t i = 0; i < target.vars.len; i++) shown[i] = bound[i] != MS_TY_NONE || i >= 16 ? bound[i] : hint[i];
    matched.bound = shown;
    body_report_arguments(body, &target, expr, &matched);
    result = finish_call(body, expr, &target, arg_tys, &matched, expected, diags_before);
    body_check_c_call(body, expr, target.ref, result, arg_tys, matched.count, matched.bound, target.vars.len);
    if (target.constructor && expected != MS_TY_NONE && body->program->diagnostics.len > diags_before &&
        result != MS_TY_NONE && ms_ty_is(&body->program->types, result, MS_BUILTIN_Result) &&
        !ms_ty_has_variable(&body->program->types, expected)) {
      const MsTyTable *types = &body->program->types;
      const MsTy unwrapped = ms_ty_unwrap_nullable(types, expected);
      const MsTy plain = unwrapped != MS_TY_NONE ? unwrapped : expected;
      if (ms_ty_is(types, plain, MS_BUILTIN_Result)) result = plain;
    }
  } else if (!body_report_call_fallback(body, expr, &target)) {
    body_fix_removed_nullable_call(body, expr);
    const bool quiet = body->quiet, reported = body->program->diagnostics.len != diags_before;
    for (uint32_t i = 0; i < expr->u.call.args.len; i++) {
      const MsExpr *value = expr->u.call.args.ptr[i].value;
      body->quiet = quiet || reported || !(value->kind == MS_E_LAMBDA && callee->kind == MS_E_MEMBER);
      (void)body_expr(body, value, MS_TY_NONE);
    }
    body->quiet = quiet;
  }
  body_target_free(&target);
  return result;
}
