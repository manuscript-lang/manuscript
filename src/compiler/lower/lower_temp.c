/* compiler/lower/lower_temp.c: temporaries that are resources. A call result passed borrowed to another call (`open().read()`,
 * `look(Door("x"))`) has no name, so nothing closes it at a scope end; it closes where its statement ends. A
 * statement with such a temporary gets a scope of its own, and the temporary lives in a slot that scope owns. */
#include "compiler/check/properties.h"
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"
#include "compiler/syntax/walk.h"

typedef struct Consumed {
  const MsFacts *facts;
  uint32_t param;
  bool found;
  bool moving; /* the parameter is `move`: a body that moves it owns it; a borrowed one is cloned where it is moved */
  bool ref_result; /* the result is a `&` view: returning the parameter lends it, the caller still owns it */
} Consumed;

static void note_consumed(void *ctx, const MsExpr *expr) {
  Consumed *state = ctx;
  const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(state->facts, expr->id) : NULL;
  state->found |= state->moving && ref != NULL && ref->kind == MS_REF_PARAM && ref->local == state->param &&
                  ms_facts_use(state->facts, expr->id) == MS_USE_MOVE;
}

/* A parameter bound to a name, assigned, or returned is handed on, though a bind only borrows it in the source. */
static void note_handed_on(void *ctx, const MsStmt *stmt) {
  const MsExpr *value = stmt->kind == MS_S_BIND ? stmt->u.bind.value : stmt->kind == MS_S_ASSIGN ? stmt->u.assign.value
                        : stmt->kind == MS_S_RETURN ? stmt->u.expr : NULL;
  if (value != NULL) {
    note_consumed(ctx, value);
    Consumed *state = ctx;
    const MsRef *ref = value->kind == MS_E_NAME ? ms_facts_ref(state->facts, value->id) : NULL;
    state->found |= ref != NULL && ref->kind == MS_REF_PARAM && ref->local == state->param &&
                    !(state->ref_result && !state->moving && stmt->kind == MS_S_RETURN);
  }
}

/* Whether the callee's body moves parameter `index` somewhere (into a field, a collection, its result): the
 * callee then owns what it was passed, and the caller must not close it too. */
static bool callee_consumes(LowerFn *fn, const MsCall *call, uint32_t index) {
  LowerTarget target;
  if (!fn_callee_target(fn, call, &target)) {
    return false;
  }
  Consumed state = {&fn->cx->program->modules.ptr[target.module].facts, index, false,
                    index < target.func->params.len && target.func->params.ptr[index]->moving, false};
  state.ref_result = ms_own_result_is_borrowed(fn->cx->program, target.module, target.node);
  const MsVisitor visitor = {.ctx = &state, .expr = note_consumed, .stmt = note_handed_on};
  ms_walk_block(&visitor, target.func->body);
  return state.found;
}

/* Whether the call `call` answers a part of a place that outlives the statement: a result that borrows from an argument
 * that is a place, or from a call that answers a part of one. */
static bool part_of_place(LowerFn *fn, const MsExpr *call, uint32_t depth) {
  const MsCall *fact = depth < 8 ? ms_facts_call(fn->facts, call->id) : NULL;
  if (fact == NULL || (fact->callee.kind != MS_REF_METHOD && fact->callee.kind != MS_REF_NATIVE && fact->callee.kind != MS_REF_FUNCTION)) {
    return false;
  }
  const MsExpr *callee = call->u.call.callee;
  const bool has_receiver = callee->kind == MS_E_MEMBER && fact->callee.kind != MS_REF_FUNCTION;
  for (uint32_t position = 0; position <= call->u.call.args.len + (has_receiver ? 1u : 0u); position++) {
    if (!ms_own_call_borrows(fn->cx->program, fact, position)) {
      continue;
    }
    const uint32_t arg = position - (has_receiver ? 1u : 0u);
    const MsExpr *source = has_receiver && position == 0 ? callee->u.member.left
                           : arg < call->u.call.args.len ? call->u.call.args.ptr[arg].value
                                                         : NULL;
    if (source == NULL) {
      continue;
    }
    if (source->kind != MS_E_CALL || part_of_place(fn, source, depth + 1)) {
      return true;
    }
  }
  return false;
}

/* A function with a body of its own: its parameters are the source of truth for what it keeps. A native may take a
 * written list's elements into its receiver (`xs.splice(i, j, [r])`), so the list is not a temporary there. */
static bool callee_has_body(LowerFn *fn, const MsCall *call) {
  if (call->callee.kind == MS_REF_NATIVE || call->callee.kind == MS_REF_OPERATION) {
    return false;
  }
  if (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD) {
    return true; /* a function value: its callee is checked as a borrower or a consumer by the call itself */
  }
  const MsFunc *callee = ms_own_find_func(fn->cx->program, &call->callee);
  return callee != NULL && !callee->bodiless && !callee->external;
}

static bool fn_call_answers_argument(LowerFn *fn, const MsExpr *expr);

/* The type the borrowed argument `index` (written as `written`) has once the callee gets it: the nullable it is
 * converted to, else its own. False when the argument is not a borrowed call result, or the call may hand a part of it
 * on in its result (it then owns what it took). */
static bool temp_type(LowerFn *fn, const MsExpr *expr, uint32_t index, const MsExpr *written, MsTy *checked) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  MsTyTable *types = &fn->cx->program->types;
  if (call == NULL || (written->kind != MS_E_CALL && !(written->kind == MS_E_LIST && callee_has_body(fn, call))) ||
      fn_arg_moves(fn, expr, call, index, written) || callee_consumes(fn, call, index) ||
      ms_own_native_get(fn->cx->program, fn->facts, written) == MS_NATIVE_GET_MAP ||
      part_of_place(fn, written, 0)) {
    return false;
  }
  const MsTy result = fn_subst(fn, ms_facts_type(fn->facts, expr->id));
  if (result == MS_TY_NONE || (ms_check_holds_resource(fn->cx->program, result) && fn->temps_keep &&
                               ms_own_call_borrows(fn->cx->program, call, index) && fn_call_answers_argument(fn, expr))) {
    return false;
  }
  *checked = fn_subst(fn, fn_read_type(fn, written));
  const size_t declared = ms_ty_param_count(types, call->callee_ty);
  if (declared != 0 && index + declared >= call->arg_count) {
    const MsTy param = fn_subst(fn, ms_ty_params(types, call->callee_ty)[index + declared - call->arg_count].ty);
    const bool viewed = ms_ty_kind(types, param) == MS_TY_CONTRACT && ms_ty_kind(types, *checked) != MS_TY_CONTRACT &&
                        fn_temp_closes(fn, *checked);
    if (!viewed && ((ms_ty_is(types, param, MS_BUILTIN_Nullable) && !ms_ty_is(types, *checked, MS_BUILTIN_Nullable)) ||
                    ms_ty_kind(types, param) == MS_TY_CONTRACT)) {
      *checked = param;
    }
  }
  return *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
}

/* The type of the call result a field is read from (`open().name`), which nothing else owns. */
static bool member_temp_type(LowerFn *fn, const MsExpr *member, MsTy *checked) {
  const MsExpr *base = member->u.member.left;
  MsTyTable *types = &fn->cx->program->types;
  const MsRef *ref = ms_facts_ref(fn->facts, member->id);
  /* `(x or d).field`: the nullable `or` builds an owner of its own, which nothing else holds. */
  const bool nullable_or = base->kind == MS_E_BINARY && base->op == MS_B_OR &&
                           ms_ty_is(types, ms_facts_type(fn->facts, base->u.bin.left->id), MS_BUILTIN_Nullable);
  if (nullable_or && ref != NULL && ref->kind == MS_REF_FIELD) {
    *checked = fn_subst(fn, ms_facts_type(fn->facts, base->id));
    return *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
  }
  if (base->kind != MS_E_CALL || ref == NULL || ref->kind != MS_REF_FIELD) {
    return false;
  }
  const MsTy field = fn_subst(fn, ms_facts_type(fn->facts, member->id));
  *checked = fn_subst(fn, ms_facts_type(fn->facts, base->id));
  const bool kept = !ms_check_holds_resource(fn->cx->program, field) || ms_facts_use(fn->facts, member->id) != MS_USE_MOVE;
  const MsCall *call = ms_facts_call(fn->facts, base->id);
  const MsFunc *callee = call != NULL ? ms_own_find_func(fn->cx->program, &call->callee) : NULL;
  for (uint32_t index = 0; callee != NULL && index < callee->params.len; index++) {
    if (callee->params.ptr[index]->moving) {
      call = NULL;
      break;
    }
  }
  const MsExpr *callee_expr = base->u.call.callee;
  const bool has_receiver = callee_expr->kind == MS_E_MEMBER && call != NULL && call->callee.kind == MS_REF_METHOD;
  bool borrows_place = false;
  bool borrows_temporary = false;
  for (uint32_t position = 0; call != NULL && position <= base->u.call.args.len + (has_receiver ? 1u : 0u); position++) {
    if (!ms_own_call_borrows(fn->cx->program, call, position)) {
      continue;
    }
    const MsExpr *source = has_receiver && position == 0 ? callee_expr->u.member.left
                           : position - (has_receiver ? 1u : 0u) < base->u.call.args.len
                               ? base->u.call.args.ptr[position - (has_receiver ? 1u : 0u)].value
                               : NULL;
    const MsNativeGet view = source != NULL && source->kind == MS_E_CALL ? ms_own_native_get(fn->cx->program, fn->facts, source) : MS_NATIVE_GET_NONE;
    if (source != NULL && source->kind == MS_E_CALL && view != MS_NATIVE_GET_LIST && view != MS_NATIVE_GET_MAP) {
      if (part_of_place(fn, source, 0)) {
        borrows_place = true;
      } else {
        borrows_temporary = true;
      }
    } else {
      borrows_place = true;
    }
  }
  if (borrows_place && !borrows_temporary) {
    return false;
  }
  return field != MS_TY_NONE && kept && *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
}

static bool index_temp_type(LowerFn *fn, const MsExpr *index, MsTy *checked) {
  MsExpr *left = NULL;
  MsExpr *at = NULL;
  if (!ms_expr_index(index, &left, &at) || left->kind != MS_E_CALL || ms_facts_use(fn->facts, index->id) == MS_USE_MOVE) {
    return false;
  }
  *checked = fn_subst(fn, ms_facts_type(fn->facts, left->id));
  return *checked != MS_TY_NONE && ms_ty_is(&fn->cx->program->types, *checked, MS_BUILTIN_List) && fn_temp_closes(fn, *checked);
}

static bool operand_temp_type(LowerFn *fn, const MsExpr *operand, MsTy *checked) {
  if (operand->kind != MS_E_CALL) {
    return false;
  }
  *checked = fn_subst(fn, ms_facts_type(fn->facts, operand->id));
  return *checked != MS_TY_NONE && fn_temp_closes(fn, *checked);
}

static MirValue own_if_closing(LowerFn *fn, bool ok, MsTy checked, MirValue value) {
  if (!ok || fn_type(fn, checked) != mir_b_ty(&fn->b, value) || !fn_owns_result(fn, value)) {
    return value;
  }
  return fn_own_temporary(fn, checked, value);
}

MirValue fn_closing_indexed(LowerFn *fn, const MsExpr *index, MirValue list) {
  MsTy checked = MS_TY_NONE;
  const bool ok = fn->temps && index_temp_type(fn, index, &checked);
  return own_if_closing(fn, ok, checked, list);
}

MirValue fn_closing_base(LowerFn *fn, const MsExpr *member, MirValue base) {
  MsTy checked = MS_TY_NONE;
  const bool ok = fn->temps && member_temp_type(fn, member, &checked);
  return own_if_closing(fn, ok, checked, base);
}

MirValue fn_closing_operand(LowerFn *fn, const MsExpr *operand, MirValue value) {
  MsTy checked = MS_TY_NONE;
  const bool ok = fn->temps && operand_temp_type(fn, operand, &checked);
  return own_if_closing(fn, ok, checked, value);
}

MirValue fn_closing_temporary(LowerFn *fn, const MsExpr *expr, uint32_t index, const MsExpr *written, MirValue value) {
  MsTy checked = MS_TY_NONE;
  if (!fn->temps || !temp_type(fn, expr, index, written, &checked) || fn_type(fn, checked) != mir_b_ty(&fn->b, value) ||
      !fn_owns_result(fn, value)) {
    return value;
  }
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsTy result = fn_node_checked(fn, expr->id);
  if (fn->temps_keep && fn->bind_scope != 0 && call != NULL && ms_check_holds_resource(fn->cx->program, result) &&
      ms_own_call_borrows(fn->cx->program, call, index)) {
    return fn_own_temporary_in(fn, fn->bind_scope - 1, checked, value);
  }
  return fn_own_temporary(fn, checked, value);
}

static bool drops_resources(LowerFn *fn, const MsExpr *callee) {
  MsTyTable *types = &fn->cx->program->types;
  const MsSpan name = ms_names_span(fn->cx->program->names, callee->u.member.name);
  if (!ms_span_is_text(name, "remove") && !ms_span_is_text(name, "splice") && !ms_span_is_text(name, "add") &&
      !ms_span_is_text(name, "clear") && !ms_span_is_text(name, "set")) {
    return false;
  }
  const MsTy owner = fn_subst(fn, fn_read_type(fn, callee->u.member.left));
  if (owner == MS_TY_NONE) {
    return false;
  }
  const bool list = ms_ty_is(types, owner, MS_BUILTIN_List) && ms_ty_arg_count(types, owner) == 1;
  const bool map = ms_ty_is(types, owner, MS_BUILTIN_Map) && ms_ty_arg_count(types, owner) == 2;
  if (!list && !map) {
    return false;
  }
  const MsTy elem = fn_subst(fn, ms_ty_args(types, owner)[list ? 0 : 1]);
  return fn_temp_closes(fn, elem);
}

static bool closure_temp(LowerFn *fn, const MsExpr *expr, const MsCall *call, uint32_t index, const MsExpr *written) {
  if (written->kind != MS_E_CALL || fn_arg_moves(fn, expr, call, index, written) || callee_consumes(fn, call, index)) {
    return false;
  }
  const MsTy ty = fn_subst(fn, fn_read_type(fn, written));
  return ty != MS_TY_NONE && ms_ty_kind(&fn->cx->program->types, ty) == MS_TY_FUNCTION && mir_needs_drop(fn->cx->module, fn_type(fn, ty));
}

typedef struct TempScan {
  LowerFn *fn;
  uint32_t skip;
  bool found;
  bool receiver;
} TempScan;

static bool conditional(const MsExpr *expr) {
  return expr->kind == MS_E_LAMBDA || expr->kind == MS_E_MATCH ||
         (expr->kind == MS_E_BINARY && (expr->op == MS_B_AND || expr->op == MS_B_OR));
}

static void scan_enter(void *ctx, const MsExpr *expr) {
  TempScan *scan = ctx;
  MsTy member = MS_TY_NONE;
  scan->found |= expr->kind == MS_E_MATCH && scan->skip == 0 && operand_temp_type(scan->fn, expr->u.match.scrutinee, &member);
  if (conditional(expr)) {
    scan->skip++;
  }
  if (expr->kind == MS_E_BINARY && (expr->op == MS_B_EQ || expr->op == MS_B_NE) && scan->skip == 0) {
    scan->found |= operand_temp_type(scan->fn, expr->u.bin.left, &member) || operand_temp_type(scan->fn, expr->u.bin.right, &member);
  }
  scan->found |= expr->kind == MS_E_MEMBER && scan->skip == 0 && member_temp_type(scan->fn, expr, &member);
  scan->found |= expr->kind == MS_E_INDEX && scan->skip == 0 && index_temp_type(scan->fn, expr, &member);
  const MsCall *call = expr->kind == MS_E_CALL && scan->skip == 0 ? ms_facts_call(scan->fn->facts, expr->id) : NULL;
  const MsExpr *callee = call != NULL ? fn_call_callee(expr) : NULL;
  if (callee != NULL && callee->kind == MS_E_MEMBER && callee->u.member.left->kind == MS_E_LIST) {
    const MsTy listed = fn_node_checked(scan->fn, callee->u.member.left->id);
    scan->receiver |= listed != MS_TY_NONE && fn_temp_closes(scan->fn, listed);
  }
  scan->found |= callee != NULL && callee->kind == MS_E_MEMBER && drops_resources(scan->fn, callee);
  for (uint32_t index = 0; call != NULL && !scan->found && index < call->arg_count; index++) {
    const MsExpr *written = call->args[index].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[index].node.node) : NULL;
    MsTy checked = MS_TY_NONE;
    scan->found = written != NULL && (temp_type(scan->fn, expr, index, written, &checked) || closure_temp(scan->fn, expr, call, index, written));
  }
}

static void scan_leave(void *ctx, const MsExpr *expr) {
  TempScan *scan = ctx;
  if (conditional(expr)) {
    scan->skip--;
  }
}

static bool call_answers_owner(LowerFn *fn, const MsExpr *value) {
  const MsCall *call = value->kind == MS_E_CALL ? ms_facts_call(fn->facts, value->id) : NULL;
  if (call == NULL || (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD)) {
    return false;
  }
  const MsFunc *callee = ms_own_find_func(fn->cx->program, &call->callee);
  return callee != NULL && !callee->bodiless && !callee->external &&
         !ms_own_result_is_borrowed(fn->cx->program, call->callee.decl.module, call->callee.decl.node);
}

static bool builds_plain_case(LowerFn *fn, const MsExpr *value) {
  const MsCall *call = value->kind == MS_E_CALL ? ms_facts_call(fn->facts, value->id) : NULL;
  if (call == NULL || call->callee.kind != MS_REF_CASE) {
    return false;
  }
  for (uint32_t index = 0; index < call->arg_count; index++) {
    const MsTy ty = call->args[index].node.node == 0 ? MS_TY_NONE : ms_facts_type(fn->facts, call->args[index].node.node);
    const MsTy concrete = ty == MS_TY_NONE ? ty : fn_subst(fn, ty);
    if (concrete == MS_TY_NONE || mir_needs_drop(fn->cx->module, fn_type(fn, concrete))) {
      return false;
    }
  }
  return true;
}

bool fn_expr_has_temporary(LowerFn *fn, const MsExpr *expr) {
  if (fn->closing == NULL) {
    return false;
  }
  TempScan scan = {.fn = fn};
  const MsVisitor visitor = {.ctx = &scan, .expr = scan_enter, .leave_expr = scan_leave};
  ms_walk_expr(&visitor, expr);
  return scan.found || scan.receiver;
}

bool fn_stmt_keeps_resource(LowerFn *fn, const MsStmt *stmt) {
  const bool binds = stmt->kind == MS_S_BIND && !(stmt->u.bind.pattern->kind == MS_P_NAME &&
                     ms_span_is_text(ms_names_span(fn->cx->program->names, stmt->u.bind.pattern->u.name), "_"));
  if (!binds && stmt->kind != MS_S_RETURN) {
    return false;
  }
  const MsNode node = binds ? stmt->u.bind.pattern->id : stmt->u.expr != NULL ? stmt->u.expr->id : 0;
  const MsTy kept = node == 0 ? MS_TY_NONE : fn_subst(fn, ms_facts_type(fn->facts, node));
  return kept != MS_TY_NONE && ms_check_holds_resource(fn->cx->program, kept);
}

bool fn_stmt_has_temporary(LowerFn *fn, const MsStmt *stmt) {
  const MsExpr *value = stmt->kind == MS_S_CALL || stmt->kind == MS_S_RETURN ? stmt->u.expr
                        : stmt->kind == MS_S_BIND                                ? stmt->u.bind.value
                                                                                 : NULL;
  if (value == NULL || fn->closing == NULL) {
    return false;
  }
  TempScan scan = {.fn = fn};
  const MsVisitor visitor = {.ctx = &scan, .expr = scan_enter, .leave_expr = scan_leave};
  fn->temps_keep = fn_stmt_keeps_resource(fn, stmt);
  ms_walk_expr(&visitor, value);
  fn->temps_keep = false;
  const MsPattern *target = stmt->kind == MS_S_BIND ? stmt->u.bind.pattern : NULL;
  const bool discarded = target != NULL && target->kind == MS_P_NAME && ms_span_is_text(ms_names_span(fn->cx->program->names, target->u.name), "_");
  if ((stmt->kind == MS_S_BIND && !discarded) || stmt->kind == MS_S_RETURN) {
    const MsNode node = stmt->kind == MS_S_BIND ? stmt->u.bind.pattern->id : value->id;
    const MsTy bound = fn_subst(fn, ms_facts_type(fn->facts, node));
    if (bound == MS_TY_NONE) {
      return false;
    }
    if (stmt->kind == MS_S_BIND && fn_temp_closes(fn, bound)) {
      return scan.receiver || scan.found;
    }
    const bool outer = ((stmt->kind == MS_S_BIND && !stmt->u.bind.is_mutable) || stmt->kind == MS_S_RETURN) &&
                       !fn_temp_closes(fn, bound) && call_answers_owner(fn, value);
    if (!outer && !(stmt->kind == MS_S_RETURN && builds_plain_case(fn, value)) &&
        (mir_needs_drop(fn->cx->module, fn_type(fn, bound)) || fn_temp_closes(fn, bound))) {
      return false;
    }
  }
  return scan.found || scan.receiver;
}

MirImm fn_close_rest(LowerFn *fn, const MsExpr *member, MirValue base, uint32_t type_id, uint32_t moved) {
  MsCheckProgram *program = fn->cx->program;
  MsTy owner = fn_subst(fn, ms_facts_type(fn->facts, member->u.member.left->id));
  owner = owner != MS_TY_NONE && ms_ty_is(&program->types, owner, MS_BUILTIN_Nullable) ? ms_ty_args(&program->types, owner)[0] : owner;
  const MsDef *def = owner != MS_TY_NONE ? ms_check_def_of(program, owner) : NULL;
  const MirTypeDef *record = &fn->cx->module->type_defs.ptr[type_id];
  const uint32_t nwords = (record->nfields + 31u) / 32u;
  uint32_t inline_word = 0;
  uint32_t *words = nwords <= 1 ? &inline_word : MS_ARENA_NEW_ARRAY(&fn->cx->module->arena, uint32_t, nwords);
  if (moved < record->nfields) {
    words[moved / 32u] |= UINT32_C(1) << (moved % 32u);
  }
  for (uint32_t at = 0; def != NULL && at < record->nfields && at < def->fields.len; at++) {
    const MirTy field_ty = record->fields[at].ty;
    const MsTy checked = ms_check_part_type(program, owner, def, def->fields.ptr[at].ty);
    if (at == moved || !fn_temp_closes(fn, checked)) {
      continue;
    }
    const MirValue field = mir_b_type_get(&fn->b, base, type_id, at, field_ty);
    const bool drops = mir_needs_drop(fn->cx->module, field_ty);
    const MirValue out = drops ? fn_move_out(fn, field, field_ty) : field;
    if (fn_pending_own(fn, checked, out) != MIR_NONE && drops) {
      words[at / 32u] |= UINT32_C(1) << (at % 32u);
    }
  }
  return mir_type_mask_make(fn->cx->module, type_id, words, nwords);
}

/* ---- taking a dying temporary's payload across an identity/projection call ---- */

typedef struct WholeReturn {
  const MsFacts *facts;
  uint32_t returns;
  uint32_t params;
  uint32_t local;
  bool same;
  MsName payloads[8];
  uint32_t npayloads;
  uint32_t payload_returns;
  const MsExpr *receiver;
} WholeReturn;

static void note_payload_match(void *ctx, const MsExpr *expr) {
  WholeReturn *counts = ctx;
  if (expr->kind != MS_E_MATCH || expr->u.match.scrutinee->kind != MS_E_NAME) {
    return;
  }
  const MsRef *ref = ms_facts_ref(counts->facts, expr->u.match.scrutinee->id);
  if (ref == NULL || ref->kind != MS_REF_PARAM || ref->local != 0 || counts->receiver != NULL) {
    return;
  }
  counts->receiver = expr->u.match.scrutinee;
  for (uint32_t arm = 0; arm < expr->u.match.arms.len; arm++) {
    const MsArm *one = expr->u.match.arms.ptr[arm];
    for (uint32_t bound = 0; bound < one->bindings.len && counts->npayloads < 8; bound++) {
      counts->payloads[counts->npayloads++] = one->bindings.ptr[bound].name;
    }
  }
}

static void count_whole_returns(void *ctx, const MsStmt *stmt) {
  WholeReturn *counts = ctx;
  if (stmt->kind != MS_S_RETURN || stmt->u.expr == NULL) {
    return;
  }
  counts->returns++;
  const MsRef *ref = stmt->u.expr->kind == MS_E_NAME ? ms_facts_ref(counts->facts, stmt->u.expr->id) : NULL;
  if (ref != NULL && ref->kind == MS_REF_LOCAL) {
    for (uint32_t at = 0; at < counts->npayloads; at++) {
      counts->payload_returns += counts->payloads[at] == stmt->u.expr->u.sym ? 1u : 0u;
    }
  }
  if (ref == NULL || ref->kind != MS_REF_PARAM) {
    return;
  }
  counts->same = counts->params == 0 || counts->local == ref->local;
  counts->local = ref->local;
  counts->params++;
}

static bool answers_argument(LowerFn *fn, const MsCall *call, bool *whole, bool *payload, uint32_t *local) {
  *whole = false;
  *payload = false;
  if (call == NULL || (call->callee.kind != MS_REF_FUNCTION && call->callee.kind != MS_REF_METHOD)) {
    return false;
  }
  const MsFunc *callee = ms_own_find_func(fn->cx->program, &call->callee);
  if (callee == NULL || callee->bodiless || callee->external) {
    return false;
  }
  WholeReturn counts = {.facts = &fn->cx->program->modules.ptr[call->callee.decl.module].facts, .same = true};
  const MsVisitor visitor = {.ctx = &counts, .stmt = count_whole_returns, .expr = note_payload_match};
  ms_walk_block(&visitor, callee->body);
  *whole = counts.returns != 0 && counts.returns == counts.params && counts.same;
  *payload = counts.returns != 0 && counts.returns == counts.payload_returns && call->callee.kind == MS_REF_METHOD;
  *local = counts.local;
  return *whole || *payload;
}

static bool fn_call_answers_argument(LowerFn *fn, const MsExpr *expr) {
  bool whole = false;
  bool payload = false;
  uint32_t local = 0;
  return answers_argument(fn, ms_facts_call(fn->facts, expr->id), &whole, &payload, &local);
}

bool fn_view_keeps_resource(LowerFn *fn, const MsExpr *call, MsTy bound) {
  return ms_check_holds_resource(fn->cx->program, bound) && !fn_call_answers_argument(fn, call);
}

MirValue fn_take_from_temporary(LowerFn *fn, const MsExpr *expr, MirValue value) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  bool whole = false;
  bool payload = false;
  uint32_t returned = 0;
  if (!answers_argument(fn, call, &whole, &payload, &returned)) {
    return MIR_NONE;
  }
  const MirValue variant = fn_view_owner(fn, value);
  const MirInst *last = variant != MIR_NONE ? mir_b_def_inst(&fn->b, variant, NULL) : fn_just_made(fn, value);
  if (last == NULL) {
    return MIR_NONE;
  }
  const uint32_t position = whole ? returned + (call->callee.kind == MS_REF_METHOD ? 1u : 0u) : 0;
  if ((!whole && !payload) || position >= last->nargs) {
    return MIR_NONE;
  }
  const MsExpr *dying = payload && !whole && fn_call_callee(expr)->kind == MS_E_MEMBER ? fn_call_callee(expr)->u.member.left : NULL;
  const MsRef *dying_ref = dying != NULL && dying->kind == MS_E_NAME ? ms_facts_ref(fn->facts, dying->id) : NULL;
  const bool name_dies = dying_ref != NULL && (dying_ref->kind == MS_REF_LOCAL || dying_ref->kind == MS_REF_PARAM) &&
                         fn_leaves_binding(fn, dying);
  if (!name_dies && !fn_fresh_owner(fn, last->args[position])) {
    return MIR_NONE;
  }
  MirValue temporary = last->args[position];
  if (whole) {
    if (mir_b_ty(&fn->b, temporary) != mir_b_ty(&fn->b, value)) {
      return MIR_NONE;
    }
    const MirValue answer = fn_move_out(fn, value, mir_b_ty(&fn->b, value));
    mir_b_disown(&fn->b, temporary);
    mir_b_forget(&fn->b, temporary);
    return answer;
  }
  const MsExpr *receiver = fn_call_callee(expr)->kind == MS_E_MEMBER ? fn_call_callee(expr)->u.member.left : NULL;
  const MsTyTable *types = &fn->cx->program->types;
  const MsTy held = receiver == NULL ? MS_TY_NONE : ms_facts_type(fn->facts, receiver->id);
  if (held == MS_TY_NONE || (!ms_ty_is(types, held, MS_BUILTIN_Nullable) && !ms_ty_is(types, held, MS_BUILTIN_Result))) {
    return MIR_NONE;
  }
  if (ms_ty_args(types, held)[0] != ms_facts_type(fn->facts, expr->id)) {
    return MIR_NONE;
  }
  if (name_dies && !fn_fresh_owner(fn, temporary)) {
    temporary = fn_expr(fn, dying, LW_MOVE);
    if (temporary == MIR_NONE) {
      return MIR_NONE;
    }
  }
  MirTy ty = MIR_VOID;
  const MirValue taken = fn_take_payload(fn, temporary, &ty);
  if (taken != MIR_NONE) {
    fn_own_if_drop(fn, taken);
  }
  return taken;
}
