/* compiler/lower/lower_place.c: place calls. A call whose callee returns the address of a part of its held
 * arguments (`ms_own_call_is_place`) is a place when those arguments are places: the callee takes each
 * parameter it does not consume by address and returns the address of the part. A `var` bound to such a call
 * and changed in place is an alias of that address, as a `var` bound to an entry is. */
#include "compiler/lower/lower_internal.h"
#include "compiler/syntax/walk.h"

enum { OK_CASE = 0 };

static bool value_callee(const MsCall *call, const MsExpr *callee) {
  const MsRefKind kind = call->callee.kind;
  return kind == MS_REF_NONE || kind == MS_REF_FIELD || (callee->kind == MS_E_NAME && (kind == MS_REF_PARAM || kind == MS_REF_LOCAL));
}

static bool is_place_call(LowerFn *fn, const MsExpr *expr) {
  const MsCall *call = expr != NULL && expr->kind == MS_E_CALL ? ms_facts_call(fn->facts, expr->id) : NULL;
  return call != NULL && ms_ty_result_ref(&fn->cx->program->types, call->callee_ty) &&
         ms_own_call_is_place(fn->cx->program, fn->facts, expr) && !lower_ty_is_view(fn->cx->module, fn_node_ty(fn, expr->id));
}

/* Whether `expr` is written as a place: a name, a field or entry path, or a call that returns an address. */
static bool names_place(LowerFn *fn, const MsExpr *expr) {
  if (expr->kind == MS_E_CALL) return is_place_call(fn, expr);
  const MsExpr *root = fn_place_root(expr, true, false);
  return root != NULL && (root->kind == MS_E_NAME || (root->kind == MS_E_CALL && is_place_call(fn, root)));
}

bool fn_held_argument(LowerFn *fn, const MsCall *call, uint32_t at, const MsExpr *written, MirValue *out) {
  /* A held argument that is a place gives its own address, so a change through the result reaches it; any other
   * argument is a value put in a slot here. */
  if (call != NULL && ms_own_call_borrows(fn->cx->program, call, at) && names_place(fn, written) && fn_borrow_address(fn, written, out)) return true;
  const MirValue value = fn->failed ? MIR_NONE : fn_expr(fn, written, LW_BORROW);
  if (value == MIR_NONE) return false;
  *out = mir_b_slot_with(&fn->b, fn_val_ty(fn, value), value, false);
  return true;
}

/* `raw_view[T](p)` (@std/internal/raw.ms) reads the `T` at `p`: its address is `p`. */
static bool is_raw_view(LowerFn *fn, const MsExpr *expr) {
  const MsCall *call = expr->kind == MS_E_CALL ? ms_facts_call(fn->facts, expr->id) : NULL;
  const MsSymbolId id = call != NULL && call->callee.kind == MS_REF_FUNCTION ? fn_symbol_at(fn->cx, call->callee.decl) : 0;
  return id != 0 && fn_is_raw_function(fn, id) && expr->u.call.args.len == 1 && lower_name_is(fn->cx, fn->cx->program->symbols.ptr[id].name, "raw_view");
}

static bool call_place_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee = fn_call_callee(expr);
  LowerTarget target = {0};
  const bool operation = call->callee.kind == MS_REF_OPERATION && callee->kind == MS_E_MEMBER;
  if (value_callee(call, callee)) return fn_call_value_address(fn, expr, callee->kind == MS_E_NAME && call->callee.kind != MS_REF_NONE ? &call->callee : NULL, addr);
  if (call->arg_count > LOWER_MAX_ARGS || (!operation && !fn_callee_target(fn, call, &target))) return false;
  target.place = true;
  MirValue args[LOWER_MAX_ARGS];
  const bool recv = (call->callee.kind == MS_REF_METHOD || operation) && callee->kind == MS_E_MEMBER;
  /* An interface value is its own address: it holds the address of what is behind it. */
  const bool dynamic = operation && fn_ty_data(fn, fn_type(fn, fn_read_type(fn, callee->u.member.left)))->kind == MK_IFACE;
  for (uint32_t at = 0; at < call->arg_count; at++) {
    const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
    if (written == NULL && recv && at == 0) written = callee->u.member.left;
    if (written == NULL) return false;
    if (dynamic && (at == 0 || fn_ty_data(fn, fn_type(fn, fn_read_type(fn, written)))->kind == MK_IFACE)) {
      if ((args[at] = fn_expr(fn, written, LW_BORROW)) == MIR_NONE) return false;
      continue;
    }
    /* The function takes every parameter it does not consume by address. A `var` or held argument gives its own
     * address, so a change through the result reaches it; any other argument is a value put in a slot here. */
    const uint8_t flags = call->args[at].flags;
    if ((flags & MS_PARAM_VAR) != 0) { if (!fn_borrow_address(fn, written, &args[at])) return false; continue; }
    if ((flags & MS_PARAM_MOVE) != 0) { if ((args[at] = fn_expr(fn, written, LW_MOVE)) == MIR_NONE) return false; continue; }
    if (!fn_held_argument(fn, call, at, written, &args[at])) return false;
  }
  if (dynamic) {
    const MirTyData *iface = fn_ty_data(fn, fn_val_ty(fn, args[0]));
    const uint32_t index = fn_operation_index(fn, callee, call->callee.index);
    mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
    *addr = fn_emit(fn, MOP_Call, args, call->arg_count, (MirImm){.tag = MI_METHOD, .a = iface->id, .b = index}, MIR_PTR);
    fn_unwind_site(fn, *addr);
    return !fn->failed;
  }
  uint32_t func = MIR_NONE;
  if (operation) {
    /* The operation of a type known here: the address form of the method that type has for it. */
    func = lower_operation_method(fn->cx, fn_subst(fn, fn_read_type(fn, callee->u.member.left)), callee->u.member.name, NULL, 0, fn_subst(fn, call->callee_ty), true);
    if (func != MIR_NONE && fn->cx->module->funcs.ptr[func].ret != MIR_PTR) func = MIR_NONE;
  } else {
    func = fn_target_instance(fn, expr, call, &target);
  }
  if (func == MIR_NONE || !fn_adapt_function_args(fn, func, call, args)) return false;
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  *addr = mir_b_call(&fn->b, func, args, call->arg_count);
  fn_unwind_site(fn, *addr); /* a fault inside leaves no address to read */
  return !fn->failed;
}

/* The address of the value inside the nullable at `addr`, or a null address when it holds none. */
static MirValue present_part(LowerFn *fn, MirValue addr, MirTy opt) {
  const MirValue held = mir_b_load(&fn->b, addr, opt);
  const LowerPick pick = lower_pick_begin(&fn->b, mir_b_opt_is_some(&fn->b, held), MIR_PTR, MM_BORROW);
  lower_pick_else(&fn->b, &pick, mir_b_ptr_alt(&fn->b, addr, mir_b_opt_alt(&fn->b, opt), MIR_OPT_SOME, 0));
  return lower_pick_end(&fn->b, &pick, mir_b_ptr_null(&fn->b));
}

static uint32_t cell_of(const LowerFn *fn, const MsExpr *name) {
  return name->kind == MS_E_NAME ? fn_cell_index(fn, fn_name_fact(fn, name), name->u.sym) : UINT32_MAX;
}

/* The address of a name or field path in an address function, stepping into each nullable on the way: a step
 * past a nullable is only written where the checker knows it holds a value. `ty` is the type at the address. */
static bool part_path(LowerFn *fn, const MsExpr *expr, MirValue *addr, MirTy *ty) {
  if (expr->kind == MS_E_NAME) {
    const uint32_t at = cell_of(fn, expr);
    if (at == UINT32_MAX || fn->closing[at] == MIR_NONE) return false;
    const bool part = fn->part_addr[at] != MIR_NONE;
    *addr = part ? fn->part_addr[at] : fn->closing[at];
    *ty = part ? fn_ty_data(fn, fn->closing_types[at])->elem : fn->closing_types[at];
    return true;
  }
  const MsRef *ref = expr->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, expr->id) : NULL;
  if (ref == NULL || ref->kind != MS_REF_FIELD || !part_path(fn, expr->u.member.left, addr, ty)) return false;
  const MirTyData *d = fn_ty_data(fn, *ty);
  if (d->is_opt) { *addr = mir_b_ptr_alt(&fn->b, *addr, d->id, MIR_OPT_SOME, 0); *ty = d->elem; d = fn_ty_data(fn, *ty); }
  if (d->kind != MK_TYPE || fn->cx->module->type_defs.ptr[d->id].c_union) return false;
  *addr = mir_b_ptr_field(&fn->b, *addr, d->id, ref->index);
  *ty = fn->cx->module->type_defs.ptr[d->id].fields[ref->index].ty;
  return true;
}

/* The address of the part a nullable borrow names, or a null address when it names nothing: a call that returns
 * one, an entry of a map, or a nullable part of a parameter. */
static bool nullable_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  if (ms_own_call_place(fn->cx->program, fn->facts, expr) == MS_PLACE_NULLABLE && !lower_ty_is_view(fn->cx->module, fn_node_ty(fn, expr->id))) return call_place_address(fn, expr, addr);
  if (expr->kind != MS_E_CALL) {
    const uint32_t at = cell_of(fn, expr);
    if (at != UINT32_MAX && fn->part_addr[at] != MIR_NONE) { *addr = fn->part_addr[at]; return true; }
    const MirTy opt = fn_node_ty(fn, expr->id);
    MirValue held = MIR_NONE;
    if (!fn_ty_data(fn, opt)->is_opt || !fn_names_outer_part(fn, expr) || !fn_borrow_address(fn, expr, &held)) return false;
    *addr = present_part(fn, held, opt);
    return true;
  }
  if (ms_own_native_get(fn->cx->program, fn->facts, expr) != MS_NATIVE_GET_MAP) return false;
  const MirValue map = fn_expr(fn, expr->u.call.callee->u.member.left, LW_BORROW);
  MirTy entry = MIR_VOID;
  *addr = map == MIR_NONE ? MIR_NONE : fn_entry_address(fn, map, expr->u.call.args.ptr[0].value, &entry);
  return *addr != MIR_NONE;
}

bool fn_borrow_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  *addr = MIR_NONE;
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) {
    /* `a or b` over a nullable borrow: the part `a` names when there is one, else `b`. */
    MirValue found = MIR_NONE, other = MIR_NONE;
    if (!nullable_address(fn, expr->u.bin.left, &found)) return false;
    const LowerPick pick = lower_pick_begin(&fn->b, mir_b_ptr_is_null(&fn->b, found), MIR_PTR, MM_BORROW);
    if (!fn_borrow_address(fn, expr->u.bin.right, &other)) return false;
    lower_pick_else(&fn->b, &pick, other);
    *addr = lower_pick_end(&fn->b, &pick, found);
    return true;
  }
  if (is_place_call(fn, expr)) return call_place_address(fn, expr, addr);
  if (expr->kind == MS_E_CALL) {
    if (!is_raw_view(fn, expr)) return false;
    *addr = fn_expr(fn, expr->u.call.args.ptr[0].value, LW_BORROW);
    return *addr != MIR_NONE;
  }
  MirVar var = 0;
  const MsExpr *root = fn_place_root(expr, true, false);
  const uint32_t cell = root != NULL ? cell_of(fn, root) : UINT32_MAX;
  const bool part = cell != UINT32_MAX && fn->part_addr[cell] != MIR_NONE;
  if (!part && expr->kind == MS_E_NAME && fn_closing_param(fn, expr, addr, &var)) return true;
  if (!part && fn_mutable_place_address(fn, expr, true, true, addr)) return true;
  /* A path through a nullable the checker knows is present: the address of what it holds. */
  MirTy ty = MIR_VOID;
  if (!fn->place || fn->failed || !part_path(fn, expr, addr, &ty)) return false;
  const MirTyData *d = fn_ty_data(fn, ty);
  if (d->is_opt && !fn_ty_data(fn, fn_type(fn, fn_read_type(fn, expr)))->is_opt) *addr = mir_b_ptr_alt(&fn->b, *addr, d->id, MIR_OPT_SOME, 0);
  return true;
}

/* Whether every argument the place call `expr` borrows from is itself a place, through chained place calls. A
 * temporary among them, or a receiver at its last use whose payload is the result, has no owner left to
 * change: the result takes the part out of it instead. */
static bool held_from_places(LowerFn *fn, const MsExpr *expr) {
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee = fn_call_callee(expr);
  if (ms_own_call_takes_receiver(fn->cx->program, fn->facts, expr)) return false;
  for (uint32_t at = 0; at < call->arg_count; at++) {
    const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
    if (written == NULL && at == 0 && callee->kind == MS_E_MEMBER) written = callee->u.member.left;
    if (written == NULL || !ms_own_call_borrows(fn->cx->program, call, at)) continue;
    if (!names_place(fn, written) || (written->kind == MS_E_CALL && !held_from_places(fn, written))) return false;
    const MsExpr *root = fn_place_root(written, true, false);
    if (root != NULL && root != written && root->kind == MS_E_CALL && !held_from_places(fn, root)) return false;
  }
  return true;
}

/* `var x = <place call>` where `x` is changed in place: `x` names the part itself. */
bool fn_bind_place_call(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!stmt->u.bind.is_mutable || fn->closing == NULL || fn->holds_value == NULL || fn->default_call != NULL || local >= fn->nvars ||
      (fn->holds_value[local] & LF_CHANGED) == 0) return false;
  if (!is_place_call(fn, value)) {
    /* The check passed the change for every type this generic code may get; with text here there is no part. */
    if (value->kind != MS_E_CALL || !ms_own_call_is_place(fn->cx->program, fn->facts, value)) return false;
    const MsSpan file = fn->cx->module->files.ptr[fn->b.func.loc.file != MIR_NONE ? fn->b.func.loc.file : 0];
    return fn_user_fail(fn, "%.*s:%u:%u: cannot change this `var` in place: with the types used here the call gives text, bytes or an interface value, "
                            "which is a view and not a part of its owner; change the owner itself, or build a value of your own to change",
                        (int)file.len, (const char *)file.ptr, value->pos.line, value->pos.column);
  }
  if (!held_from_places(fn, value)) return false;
  const MirTy ty = fn_node_ty(fn, value->id);
  MirValue addr = MIR_NONE;
  if (fn_ty_data(fn, ty)->kind == MK_VOID || mir_is_scalar(fn->cx->module, ty) || !call_place_address(fn, value, &addr)) return false;
  fn->closing[local] = addr; fn->closing_var[local] = true; fn->closing_types[local] = ty;
  if (fn->shared != NULL) fn->shared[local] = LOWER_SHARED_BORROWED;
  return true;
}

/* `var x = a.b` that the ownership pass made an exclusive borrow of a `var` owner's field: `x` names the field. */
bool fn_bind_var_field(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!fn_borrows_var_field(fn, stmt) || fn->closing == NULL || fn->default_call != NULL || local >= fn->nvars) return false;
  MirValue addr = MIR_NONE;
  if (!fn_mutable_place_address(fn, value, true, true, &addr)) return fn_fail(fn, "a `var` borrow of a field has no address at %u:%u", value->pos.line, value->pos.column);
  fn->closing[local] = addr; fn->closing_var[local] = true; fn->closing_types[local] = fn_node_ty(fn, value->id);
  if (fn->shared != NULL) fn->shared[local] = LOWER_SHARED_BORROWED;
  return true;
}

/* Whether `expr` names a part that outlives this function: a path from a parameter, from a local that is itself
 * such a part's address, or from a call that returns one. A local value of this function has an address too, but
 * it dies with the frame, so it is never a `&` result. */
bool fn_names_outer_part(LowerFn *fn, const MsExpr *expr) {
  if (expr->kind == MS_E_BINARY && expr->op == MS_B_OR) return fn_names_outer_part(fn, expr->u.bin.right);
  if (expr->kind == MS_E_CALL) return is_place_call(fn, expr) || is_raw_view(fn, expr);
  const MsExpr *root = fn_place_root(expr, true, false);
  if (root != NULL && root->kind == MS_E_CALL) return is_place_call(fn, root);
  const MsRef *ref = root != NULL && root->kind == MS_E_NAME ? fn_name_fact(fn, root) : NULL;
  if (ref == NULL) return false;
  if (ref->kind == MS_REF_PARAM) return true;
  return ref->kind == MS_REF_LOCAL && ref->local < fn->nvars && fn->shared != NULL && fn->shared[ref->local] == LOWER_SHARED_BORROWED &&
         fn->closing != NULL && fn->closing[ref->local] != MIR_NONE;
}

bool fn_result_address(LowerFn *fn, const MsExpr *expr, MirValue *addr) {
  *addr = MIR_NONE;
  if (fn->place_nullable && ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, expr->id), MS_BUILTIN_Nullable)) {
    /* A `&T?` result written as a nullable: `null`, or another nullable borrow handed on. */
    const MsRef *ref = expr->kind == MS_E_NAME ? ms_facts_ref(fn->facts, expr->id) : NULL;
    if (ref != NULL && ref->kind == MS_REF_CASE) { *addr = mir_b_ptr_null(&fn->b); return true; }
    return nullable_address(fn, expr, addr);
  }
  return fn_names_outer_part(fn, expr) && fn_borrow_address(fn, expr, addr);
}

/* `if x := <result>` in an address function, where the Result is a part that outlives it: `x` is the address of
 * the value it holds, so `x` can be the function's result. Gives the tested Result and its address. */
bool fn_if_part(LowerFn *fn, const MsExpr *cnd, MirValue *tested, MirValue *cell) {
  *cell = MIR_NONE;
  const MirTy ty = fn_node_ty(fn, cnd->id);
  if (!fn->place || fn->default_call != NULL || cnd->kind == MS_E_CALL || !lower_result_def(fn->cx->module, ty, NULL) ||
      !fn_names_outer_part(fn, cnd) || !fn_borrow_address(fn, cnd, cell)) return false;
  *tested = mir_b_load(&fn->b, *cell, ty);
  return true;
}

bool fn_if_part_bound(LowerFn *fn, uint32_t local, MirTy ty, MirValue cell) {
  const MirTyData *d = fn_ty_data(fn, ty);
  const MirAltDef *alt = &fn->cx->module->alts.ptr[d->id];
  return alt->cases[OK_CASE].nfields > 0 && fn_bind_address(fn, local, alt->cases[OK_CASE].fields[0].ty, mir_b_ptr_alt(&fn->b, cell, d->id, OK_CASE, 0));
}

/* Makes local `local` a name for the value at `addr`: reads load through it and changes reach it. */
bool fn_bind_address(LowerFn *fn, uint32_t local, MirTy ty, MirValue addr) {
  if (addr == MIR_NONE || fn->closing == NULL || local >= fn->nvars || fn_ty_data(fn, ty)->kind == MK_VOID) return false;
  fn->closing[local] = addr; fn->closing_var[local] = true; fn->closing_types[local] = ty;
  if (fn->shared != NULL) fn->shared[local] = LOWER_SHARED_BORROWED;
  return true;
}

/* In a function that returns an address, every local that names a part of a held parameter is that part's
 * address, so a part reached through a local can still be returned as an address. */
bool fn_bind_place_alias(LowerFn *fn, const MsStmt *stmt, uint32_t local) {
  const MsExpr *value = stmt->u.bind.value;
  if (!fn->place || fn->default_call != NULL) return false;
  MirValue addr = MIR_NONE;
  const MirTy ty = fn_node_ty(fn, value->id);
  if (!fn_ty_data(fn, ty)->is_opt) return fn_result_address(fn, value, &addr) && fn_bind_address(fn, local, ty, addr);
  if (!nullable_address(fn, value, &addr)) return false;
  /* A nullable borrow: the local reads as a nullable view kept in a cell here, and remembers the part's address. */
  const MirValue view = lower_opt_view_at(&fn->b, addr, ty);
  if (!fn_bind_address(fn, local, ty, mir_b_slot_with(&fn->b, ty, view, false))) return false;
  fn->part_addr[local] = addr;
  return true;
}

/* Calls `on` with the root name of every place the place call `expr` is held from, through chained place calls. */
void fn_place_call_owners(LowerFn *fn, const MsExpr *expr, void (*on)(void *ctx, const MsExpr *root), void *ctx) {
  if (!is_place_call(fn, expr)) return;
  const MsCall *call = ms_facts_call(fn->facts, expr->id);
  const MsExpr *callee = fn_call_callee(expr);
  for (uint32_t at = 0; at < call->arg_count; at++) {
    const MsExpr *written = call->args[at].source == MS_ARG_WRITTEN ? fn_written_arg(expr, call->args[at].node.node) : NULL;
    if (written == NULL && at == 0 && callee->kind == MS_E_MEMBER) written = callee->u.member.left;
    if (written == NULL || !ms_own_call_borrows(fn->cx->program, call, at)) continue;
    const MsExpr *root = fn_place_root(written, true, false);
    if (written->kind == MS_E_CALL) fn_place_call_owners(fn, written, on, ctx);
    else if (root != NULL && root->kind == MS_E_NAME) on(ctx, root);
  }
}

/* The held arguments of a place call are read through their addresses, so a local among them lives in a cell. */
void fn_share_owner(LowerFn *fn, const MsExpr *root) {
  const MsRef *ref = fn_name_fact(fn, root);
  if (ref != NULL && ref->kind == MS_REF_LOCAL && ref->local < fn->nvars) fn->shared[ref->local] = LOWER_SHARED;
  else if (ref != NULL && ref->kind == MS_REF_PARAM && ref->local < 32) fn->shared_params |= 1u << ref->local;
}

static void share_owner(void *ctx, const MsExpr *root) { fn_share_owner(ctx, root); }
void fn_share_place_owners(LowerFn *fn, const MsExpr *expr) { fn_place_call_owners(fn, expr, share_owner, fn); }
