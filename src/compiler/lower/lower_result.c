/* compiler/lower/lower_result.c: unary operators, `try`, and the Result a failable function returns. A function
 * whose result is a Result returns `ok(value)` for a value of the ok type and `err(error)` for any other; `try e`
 * returns the error of a failed `e` from the function and otherwise is the ok payload. */
#include "compiler/lower/lower_fn.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/mir/mir_layout.h"
#include "compiler/own/entry.h"
#include "compiler/own/result_borrows.h"

enum { OK_CASE = 0, ERR_CASE = 1 };

static const MirAltDef *result_def(const LowerFn *fn, MirTy ty, uint32_t *id) {
  const MirModule *module = fn->cx->module;
  const MirTyData *data = mir_ty_data(module, ty);
  if (data->kind != MK_ALT || module->alts.ptr[data->id].std != MSTD_RESULT) {
    return NULL;
  }
  *id = data->id;
  return &module->alts.ptr[data->id];
}

static MirValue build_case(LowerFn *fn, uint32_t alt, uint32_t which, MirValue payload, MirTy ty) {
  const bool has_field = fn->cx->module->alts.ptr[alt].cases[which].nfields > 0;
  if (payload == MIR_NONE && has_field) {
    payload = mir_b_unit(&fn->b);
  }
  const bool view = has_field && (fn->cx->module->alts.ptr[alt].borrowed >> which & 1u) != 0;
  return fn_emit(fn, view ? MOP_AltView : MOP_AltNew, &payload, payload == MIR_NONE ? 0 : 1, mir_imm_case(alt, which),
                 ty);
}

static void return_absent(LowerFn *fn, const MirTyData *ret) {
  MirValue absent = ret->kind == MK_OPT ? mir_b_opt_none(&fn->b, fn->ret) : fn_default_result(fn);
  if (absent != MIR_NONE) {
    mir_b_disown(&fn->b, absent);
  }
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, absent);
}

/* Whether the end of the body may be reached: a function that returns a value has returned on every path the
 * checker allows, so what follows its last statement is unreachable. A Result whose ok case holds nothing, a
 * Void function and a nullable (which returns `none`) end by returning. */
bool fn_end_is_reachable(LowerFn *fn) {
  uint32_t alt = 0;
  const MirAltDef *def = result_def(fn, fn->ret, &alt);
  if (def != NULL) {
    const MirCaseDef *ok = &def->cases[OK_CASE];
    return ok->nfields == 0 || ok->fields[0].ty == MIR_VOID;
  }
  return fn->ret == MIR_VOID || fn->decl_void || mir_ty_data(fn->cx->module, fn->ret)->kind == MK_OPT;
}

/* A call's borrowing-variant result is read as the ordinary Result, a borrow of the variant its scope owns. */
MirValue fn_view_as_plain(LowerFn *fn, MirValue result, MirTy plain) {
  if (result == MIR_NONE || mir_b_ty(&fn->b, result) == plain || mir_ty_data(fn->cx->module, plain)->kind != MK_ALT ||
      fn->cx->module->alts.ptr[mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, result))->id].borrowed == 0) {
    return result;
  }
  const MirValue read = mir_b_emit1(&fn->b, MOP_AltPlain, result, mir_imm_none(), plain);
  fn->viewed = fn_grow(fn, fn->viewed, &fn->cviewed, fn->nviewed, sizeof(*fn->viewed));
  fn->viewed[fn->nviewed].plain = read;
  fn->viewed[fn->nviewed++].owner = result;
  return read;
}

/* Whether the function returns a borrowing variant of Result (`&T!`). */
bool fn_returns_view(const LowerFn *fn) {
  const MirTyData *data = mir_ty_data(fn->cx->module, fn->ret);
  return data->kind == MK_ALT && fn->cx->module->alts.ptr[data->id].borrowed != 0 &&
         fn->cx->module->alts.ptr[data->id].std == MSTD_RESULT;
}

/* Whether `expr` reads a name or field the function does not own and its use does not move: a parameter taken by
 * borrow, a pattern name bound to a part of one. */
static bool place_borrowed(const LowerFn *fn, const MsExpr *expr) {
  const bool place = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER;
  return place && ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE && !fn_leaves_binding(fn, expr);
}

/* `return ok(part)`, `return error(e)` or `return call()` in a function that returns a borrowing variant: the `ok`
 * payload is borrowed from where it is read, an error is owned, and a forwarded call hands its variant on. False when
 * the expression is none of these. */
bool fn_return_view(LowerFn *fn, const MsExpr *expr, MirValue *out) {
  const MsCall *call = expr->kind == MS_E_CALL ? ms_facts_call(fn->facts, expr->id) : NULL;
  if (fn->default_exit != NULL) {
    return false;
  }
  if (call != NULL && call->callee.kind == MS_REF_CASE && call->arg_count == 1 && expr->u.call.args.len == 1) {
    const uint32_t which = call->callee.index == OK_CASE ? OK_CASE : ERR_CASE;
    const MsExpr *written = expr->u.call.args.ptr[0].value;
    /* An error read from a place an argument holds stays that argument's (case 2); a built one moves in (case 1). */
    const MirValue payload = fn_expr(fn, written, which == OK_CASE || place_borrowed(fn, written) ? LW_BORROW : LW_MOVE);
    if (payload == MIR_NONE) {
      *out = MIR_NONE;
      return true;
    }
    uint32_t alt = 0;
    (void)result_def(fn, fn->ret, &alt);
    const bool held = which == ERR_CASE && mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, payload)) && !fn_fresh_owner(fn, payload) &&
                      place_borrowed(fn, written);
    *out = build_case(fn, alt, held ? ERR_CASE + 1 : which, payload, fn->ret);
    return true;
  }
  const MirValue handed = fn_expr(fn, expr, LW_BORROW);
  const MirValue owner = fn_view_owner(fn, handed);
  if (owner != MIR_NONE) {
    *out = owner;
    return true;
  }
  /* A Result an argument holds, handed on whole: both cases view what it keeps, so nothing is copied. */
  if (handed != MIR_NONE && mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, handed))->kind == MK_ALT) {
    *out = fn_emit1(fn, MOP_AltBorrow, handed, mir_imm_none(), fn->ret);
    return true;
  }
  *out = MIR_NONE;
  return !fn->failed;
}

MirValue fn_view_owner(const LowerFn *fn, MirValue value) {
  for (uint32_t index = 0; index < fn->nviewed; index++) {
    if (fn->viewed[index].plain == value) {
      return fn->viewed[index].owner;
    }
  }
  return MIR_NONE;
}

MirValue fn_result_wrap(LowerFn *fn, MirValue value) {
  uint32_t alt = 0;
  const MirAltDef *def = result_def(fn, fn->ret, &alt);
  if (def == NULL || (value != MIR_NONE && mir_b_ty(&fn->b, value) == fn->ret)) {
    return value;
  }
  const MirCaseDef *ok = &def->cases[OK_CASE];
  const MirTy ok_ty = ok->nfields > 0 ? ok->fields[0].ty : MIR_VOID;
  const bool is_ok = value == MIR_NONE || ok_ty == MIR_VOID || mir_b_ty(&fn->b, value) == ok_ty;
  const bool empty = is_ok && ok_ty == MIR_VOID;
  const MirValue wrapped = empty ? build_case(fn, alt, OK_CASE, MIR_NONE, fn->ret)
                                 : build_case(fn, alt, is_ok ? OK_CASE : ERR_CASE, value, fn->ret);
  /* The function returns it, so the scope that owns every fresh result must not drop it. */
  mir_b_disown(&fn->b, wrapped);
  return wrapped;
}

/* `value?` on a nullable: the payload when present; when absent the function returns `none` (or, in a function
 * that returns nothing, just returns). */
static MirValue try_optional(LowerFn *fn, const MsExpr *expr, MirValue value) {
  const MirTy opt_ty = mir_b_ty(&fn->b, value);
  const MirTyData *ret = mir_ty_data(fn->cx->module, fn->ret);
  if (ret->kind != MK_OPT && fn->ret != MIR_VOID && !fn->decl_void) {
    return fn_fail(fn, "`?` on a nullable needs a function that returns a nullable or nothing") ? MIR_NONE : MIR_NONE;
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue present = mir_b_opt_is_some(&fn->b, value);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  mir_b_cond_seal(&fn->b, present, some_block, none_block);
  mir_b_switch_to(&fn->b, none_block);
  return_absent(fn, ret);
  mir_b_switch_to(&fn->b, some_block);
  const MirTy payload = mir_ty_data(fn->cx->module, opt_ty)->elem;
  return mir_b_opt_get(&fn->b, value, payload);
}

/* `place?.change()` where `place` is a field that lies in its record and holds a boxed optional (a recursive record's
 * child): the payload is the heap block itself, so the method changes it where it lies. Nothing is taken, unboxed,
 * freed or allocated again, and nothing is put back. False (with nothing emitted) for any other optional. */
static bool try_boxed_payload(LowerFn *fn, const MsExpr *expr, const MsExpr *place, MirValue home, VarSlot *out) {
  const MirTy opt_ty = fn_type(fn, ms_facts_type(fn->facts, place->id));
  const MirTyData *opt = mir_ty_data(fn->cx->module, opt_ty);
  const MirTyData *ret = mir_ty_data(fn->cx->module, fn->ret);
  if (opt->kind != MK_OPT || !mir_ty_opt_boxed(fn->cx->module, opt->elem) || home == MIR_NONE ||
      (ret->kind != MK_OPT && fn->ret != MIR_VOID && !fn->decl_void)) {
    return false;
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue held = mir_b_load(&fn->b, home, opt_ty);
  const MirValue present = mir_b_opt_is_some(&fn->b, held);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  mir_b_cond_seal(&fn->b, present, some_block, none_block);
  mir_b_switch_to(&fn->b, none_block);
  return_absent(fn, ret);
  mir_b_switch_to(&fn->b, some_block);
  const MirValue slot = mir_b_emit1(&fn->b, MOP_OptAddr, held, mir_imm_none(), MIR_PTR);
  *out = (VarSlot){place, slot, opt->elem, MIR_NONE, true, MIR_NONE, MIR_NONE, NULL};
  return true;
}

/* `place?.change()`: the optional `place` holds is taken; absent, the function returns as `?` does (the
 * optional put back); present, its payload moves into a slot the method changes, and `fn_var_slots_back`
 * wraps it and stores it into `place` again. */
MirValue fn_try_var_slot(LowerFn *fn, const MsExpr *expr, VarSlot *out) {
  const MsExpr *place = expr->u.bin.left;
  const MirTyData *ret = mir_ty_data(fn->cx->module, fn->ret);
  MirValue taken;
  MirValue record = MIR_NONE;
  MirValue home = MIR_NONE;
  VarSlot *outer = NULL;
  const MsExpr *base = place->kind == MS_E_MEMBER ? place->u.member.left : NULL;
  if (base != NULL && base->kind == MS_E_UNARY && base->op == MS_U_TRY && !fn_place_changeable(fn, place)) {
    /* `a?.b?.change()`: `a`'s payload moves into a slot, and the optional `b` is taken from the field there. */
    outer = MS_ARENA_NEW(&fn->cx->module->arena, VarSlot);
    const MirValue payload = fn_try_var_slot(fn, base, outer);
    const MsRef *field = ms_facts_ref(fn->facts, place->id);
    const MirTyData *owner = payload != MIR_NONE ? mir_ty_data(fn->cx->module, outer->ty) : NULL;
    if (payload == MIR_NONE || field == NULL || owner == NULL || owner->kind != MK_TYPE) {
      return MIR_NONE;
    }
    home = mir_b_ptr_field(&fn->b, payload, owner->id, field->index);
    const MirTy element = fn_type(fn, ms_facts_type(fn->facts, place->id));
    taken = mir_b_take(&fn->b, home, element);
  } else if (fn_field_address(fn, place, &home) && try_boxed_payload(fn, expr, place, home, out)) {
    return out->slot;
  } else if (fn_list_element_addr(fn, place, &home)) { /* an optional element: taken out of its place in the list, put back there */
    if (home == MIR_NONE) {
      return MIR_NONE;
    }
    const MirTy element = fn_type(fn, ms_facts_type(fn->facts, place->id));
    taken = mir_b_take(&fn->b, home, element);
  } else if (!fn_take_field(fn, place, &record, &taken) && !fn_take_place(fn, place, &taken)) {
    return MIR_NONE;
  }
  if (taken == MIR_NONE) {
    return MIR_NONE;
  }
  const MirTy opt_ty = mir_b_ty(&fn->b, taken);
  const MirTyData *opt = mir_ty_data(fn->cx->module, opt_ty);
  if (opt->kind != MK_OPT || (ret->kind != MK_OPT && fn->ret != MIR_VOID && !fn->decl_void)) {
    return fn_fail(fn, "`?` on a nullable needs a function that returns a nullable or nothing") ? MIR_NONE : MIR_NONE;
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue present = mir_b_opt_is_some(&fn->b, taken);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock none_block = mir_b_new_block(&fn->b);
  mir_b_cond_seal(&fn->b, present, some_block, none_block);
  mir_b_switch_to(&fn->b, none_block);
  if (home != MIR_NONE) {
    mir_b_store_or_put(&fn->b, home, taken, mir_needs_drop(fn->cx->module, opt_ty));
    if (outer != NULL && !fn_var_slots_back(fn, outer, 1)) { /* `a`'s payload goes back before the function returns */
      return MIR_NONE;
    }
  } else if (!(record != MIR_NONE ? fn_put_field(fn, place, record, taken) : fn_put_place(fn, place, taken))) {
    return MIR_NONE;
  }
  return_absent(fn, ret);
  mir_b_switch_to(&fn->b, some_block);
  /* The slot owns the payload while the call runs, and the writeback makes the nullable again from it. */
  const bool owns_elem = mir_needs_drop(fn->cx->module, opt->elem);
  const MirValue payload = owns_elem ? mir_b_opt_unbox(&fn->b, taken, opt->elem) : mir_b_opt_get(&fn->b, taken, opt->elem);
  const MirValue slot = mir_b_slot(&fn->b, opt->elem);
  mir_b_store_or_put(&fn->b, slot, payload, owns_elem);
  *out = (VarSlot){place, slot, opt->elem, record, false, home, opt_ty, outer};
  return slot;
}

/* Returns `err` as the failure of the function (or of the call whose default omitted the `?`): its scope is unwound. */
static bool relay_error(LowerFn *fn, MirValue err, uint32_t ret_alt, MirTy ret, bool borrows_out, const DefaultExit *leaves) {
  const MirValue failed = build_case(fn, ret_alt, borrows_out ? ERR_CASE + 1 : ERR_CASE, err, ret);
  mir_b_disown(&fn->b, failed);
  if (leaves != NULL) {
    fn_scope_unwind(fn, leaves->keep);
    mir_b_br(&fn->b, leaves->join, &failed, 1);
    return true;
  }
  fn_scope_unwind(fn, 0);
  mir_b_ret(&fn->b, failed);
  return true;
}

/* The error of a failed call result in its borrowing variant: the `ok` payload borrows an argument, but an error built
 * by the callee (case 1) is the variant's own, so a `?` takes it out and copies nothing. Case 2 is an error an
 * argument holds: a `&T!` function hands it on as a borrow, and any other relay copies it. Each case leaves the
 * function on its own path, so the scope drops what each one left in the variant. */
static bool return_variant_error(LowerFn *fn, MirValue variant, MirTy err_ty, uint32_t ret_alt, MirTy ret,
                                 bool borrows_out, const DefaultExit *leaves) {
  const uint32_t id = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, variant))->id;
  const MirValue tag = mir_b_alt_tag(&fn->b, variant);
  const MirValue built = mir_b_icmp(&fn->b, MCC_EQ, tag, mir_b_iconst(&fn->b, ERR_CASE));
  const MirBlock owned_block = mir_b_new_block(&fn->b);
  const MirBlock held_block = mir_b_new_block(&fn->b);
  mir_b_cond_enter(&fn->b, built, owned_block, held_block);
  if (!relay_error(fn, mir_b_alt_take(&fn->b, variant, id, ERR_CASE, 0, err_ty), ret_alt, ret, false, leaves)) {
    return false;
  }
  mir_b_switch_to(&fn->b, held_block);
  const MirValue borrowed = mir_b_alt_get(&fn->b, variant, id, ERR_CASE + 1, 0, err_ty);
  return relay_error(fn, borrows_out ? borrowed : fn_relay_clone(fn, borrowed), ret_alt, ret, borrows_out, leaves);
}

/* Leaves the function with the error of the failed Result `value`: its scope is unwound and the error is the function's. */
bool fn_return_error(LowerFn *fn, MirValue value) {
  uint32_t alt = 0;
  const MirAltDef *def = result_def(fn, mir_b_ty(&fn->b, value), &alt);
  uint32_t ret_alt = 0;
  const DefaultExit *leaves = fn->default_exit; /* a `?` in a default leaves the call that omitted it */
  const MirTy ret = leaves != NULL ? leaves->ret : fn->ret;
  if (def == NULL || result_def(fn, ret, &ret_alt) == NULL || def->cases[ERR_CASE].nfields == 0) {
    return fn_fail(fn, "`try` needs a Result operand in a function that returns a Result");
  }
  const MirTy err_ty = def->cases[ERR_CASE].fields[0].ty;
  const MirTy ret_err = fn->cx->module->alts.ptr[ret_alt].cases[ERR_CASE].nfields > 0
                            ? fn->cx->module->alts.ptr[ret_alt].cases[ERR_CASE].fields[0].ty
                            : MIR_VOID;
  if (err_ty != ret_err) {
    return fn_fail(fn, "`try` of a Result whose error type differs from the function's is not lowered yet");
  }
  /* The error moves out of an operand the function owns, which its scope then drops without it. */
  const bool drops = mir_needs_drop(fn->cx->module, err_ty);
  const bool owned = drops && fn_fresh_owner(fn, value);
  /* A `&T!` function hands a borrowed error on as a borrow (case 2); any other relay of one copies it. A call's
   * variant this function owns is not borrowed: the error it built (case 1) moves out of it. */
  const bool borrows_out = drops && !owned && leaves == NULL && fn_returns_view(fn);
  const MirValue variant = drops && !owned ? fn_view_owner(fn, value) : MIR_NONE;
  if (variant != MIR_NONE) {
    return return_variant_error(fn, variant, err_ty, ret_alt, ret, borrows_out, leaves);
  }
  MirValue err = mir_b_alt_load_or_take(&fn->b, value, alt, ERR_CASE, 0, err_ty, owned);
  if (drops && !owned && !borrows_out) {
    err = fn_relay_clone(fn, err); /* a Result something else owns (a borrowed parameter) keeps its error: the relay copies it */
  }
  return relay_error(fn, err, ret_alt, ret, borrows_out, leaves);
}

MirValue fn_try(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  /* A narrowed name at its last use hands its payload to the `?`: its new owner closes it. */
  const MsExpr *operand = expr->u.bin.left;
  const bool hands_on = want == LW_MOVE && operand->kind == MS_E_NAME && fn->facts->last != NULL &&
                        fn->facts->last[operand->id] != 0 && fn_read_type(fn, operand) != ms_facts_type(fn->facts, operand->id);
  MirValue value = fn_expr(fn, operand, hands_on ? LW_MOVE : LW_BORROW);
  uint32_t alt = 0;
  if (value == MIR_NONE) {
    return MIR_NONE;
  }
  if (expr->u.bin.left->kind == MS_E_CALL && fn_is_borrowed_view(fn, value)) {
    /* A call that answers its dying temporary argument (`id(open(path))?`) hands the temporary's payload to the new owner;
     * a read in place (`id(open(path))?.size`) leaves it to this statement's scope, which then holds the temporary. */
    const MirValue answered = fn_take_from_temporary(fn, expr->u.bin.left, value);
    if (answered != MIR_NONE && want != LW_MOVE) {
      fn_own(fn, fn_scope(fn), answered);
    }
    value = answered != MIR_NONE ? answered : value;
  }
  const bool fresh = want == LW_MOVE && fn_fresh_owner(fn, value);
  if (mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, value))->kind == MK_OPT) {
    return try_optional(fn, expr, value);
  }
  const MirAltDef *def = result_def(fn, mir_b_ty(&fn->b, value), &alt);
  if (def == NULL) {
    (void)fn_fail(fn, "`try` needs a Result operand in a function that returns a Result");
    return MIR_NONE;
  }
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  const MirValue tag = mir_b_alt_tag(&fn->b, value);
  const MirValue is_ok = mir_b_icmp(&fn->b, MCC_EQ, tag, mir_b_iconst(&fn->b, OK_CASE));
  const MirBlock ok_block = mir_b_new_block(&fn->b);
  const MirBlock err_block = mir_b_new_block(&fn->b);
  mir_b_cond_seal(&fn->b, is_ok, ok_block, err_block);
  mir_b_switch_to(&fn->b, err_block);
  if (!fn_return_error(fn, value)) {
    return MIR_NONE;
  }
  mir_b_switch_to(&fn->b, ok_block);
  const MirCaseDef *ok = &def->cases[OK_CASE];
  if (ok->nfields == 0) {
    return mir_b_unit(&fn->b);
  }
  /* A payload of a Result nothing else owns moves out of it, so that its new owner closes it. */
  const bool takes = fresh && mir_needs_drop(fn->cx->module, ok->fields[0].ty);
  const MirValue payload = fn_emit1(fn, takes ? MOP_AltTake : MOP_AltGet, value, mir_imm_altfield(alt, OK_CASE, 0),
                                    ok->fields[0].ty);
  if (fresh) {
    /* The payload was all the `ok` case held: the Result is finished here, so a path that skipped this `?` (an
     * `if` around it) joins one that ran it with nothing left half-moved, and a plain payload leaves no drop. */
    mir_b_alt_release(&fn->b, value, alt, OK_CASE, 1);
  }
  return payload;
}

MirValue fn_unary(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  if (expr->op == MS_U_TRY) {
    return fn_try(fn, expr, want);
  }
  const MsExpr *inner = expr->u.bin.left;
  uint64_t bits = 0;
  if (expr->op == MS_U_NEG && inner->kind == MS_E_NUMBER &&
      fn_type(fn, ms_facts_type(fn->facts, inner->id)) == MIR_INT &&
      fn_number_bits(ms_names_span(fn->cx->program->names, inner->u.sym), &bits)) {
    /* A negative literal is one constant, so Int's lowest value needs no overflowing negation. */
    return mir_b_iconst(&fn->b, (int64_t)(0 - bits));
  }
  const MirValue operand = fn_expr(fn, expr->u.bin.left, LW_BORROW);
  if (operand == MIR_NONE || expr->op == MS_U_PLUS) {
    return operand;
  }
  const MirTy ty = mir_b_ty(&fn->b, operand);
  mir_b_set_loc(&fn->b, fn_loc(fn, expr->pos));
  if (expr->op == MS_U_BITNOT) {
    return fn_bitwise_not(fn, operand);
  }
  if (expr->op == MS_U_NOT) {
    return mir_b_emit2(&fn->b, MOP_Xor, operand, mir_b_bconst(&fn->b, true), mir_imm_none(), MIR_BOOL);
  }
  if (ty == MIR_FLOAT || ty == MIR_FLOAT32) {
    return mir_b_emit1(&fn->b, MOP_FNeg, operand, mir_imm_none(), ty);
  }
  MirValue negated;
  if (expr->op == MS_U_NEG && fn_object_negate(fn, operand, &negated)) {
    return negated;
  }
  return fn_emit1(fn, MOP_INegChk, operand, mir_imm_none(), ty);
}

/* ---- `x or d`, logical operators, `if x := v`, and map/list entry probes ---- */

bool fn_call_views_argument(const LowerFn *fn, const MsExpr *call) {
  const MsCall *fact = ms_facts_call(fn->facts, call->id);
  if (fact == NULL) {
    return false;
  }
  for (uint32_t position = 0; position <= fact->arg_count; position++) {
    if (ms_own_call_borrows(fn->cx->program, fact, position)) {
      return true;
    }
  }
  return false;
}

static MirValue lower_or_view(LowerFn *fn, const MsExpr *expr, MirValue left, MirValue present, MirTy opt_ty, MirTy result_ty,
                              MirBlock some_block, MirBlock null_block, MirBlock join) {
  (void)present;
  const MirVar either = mir_b_declare_var(&fn->b, opt_ty, MM_BORROW);
  const MirVar holder = mir_b_declare_var(&fn->b, opt_ty, MM_MOVE);
  (void)some_block;
  const MirValue empty = mir_b_opt_none(&fn->b, opt_ty);
  mir_b_def_var(&fn->b, either, left);
  mir_b_def_var(&fn->b, holder, empty);
  mir_b_jmp(&fn->b, join);
  mir_b_switch_to(&fn->b, null_block);
  (void)fn_scope_begin(fn);
  const bool saved_temps = fn->temps;
  fn->temps = saved_temps || fn_expr_has_temporary(fn, expr->u.bin.right);
  const bool place = expr->u.bin.right->kind == MS_E_NAME;
  MirValue other = fn_expr(fn, expr->u.bin.right, place ? LW_BORROW : LW_MOVE);
  fn->temps = saved_temps;
  if (other == MIR_NONE) {
    return MIR_NONE;
  }
  if (!place) {
    mir_b_disown(&fn->b, other);
  }
  const MirValue held = place ? mir_b_opt_view(&fn->b, other, opt_ty) : mir_b_opt_some(&fn->b, other, opt_ty);
  mir_b_def_var(&fn->b, either, held);
  mir_b_def_var(&fn->b, holder, place ? mir_b_opt_none(&fn->b, opt_ty) : held);
  fn_scope_end(fn);
  mir_b_jmp_enter(&fn->b, join);
  const MirValue kept = mir_b_use_var(&fn->b, holder);
  fn_own(fn, fn_scope(fn), kept);
  const MirValue chosen = mir_b_use_var(&fn->b, either);
  return mir_b_opt_get(&fn->b, chosen, result_ty);
}

static MirValue lower_or_nullable_view(LowerFn *fn, const MsExpr *expr, MirValue left, MirTy opt_ty, MirBlock null_block, MirBlock join) {
  const MirVar either = mir_b_declare_var(&fn->b, opt_ty, MM_BORROW);
  mir_b_def_var(&fn->b, either, left);
  mir_b_jmp(&fn->b, join);
  mir_b_switch_to(&fn->b, null_block);
  const MirValue other = fn_expr(fn, expr->u.bin.right, LW_BORROW);
  if (other == MIR_NONE) {
    return MIR_NONE;
  }
  mir_b_def_var(&fn->b, either, other);
  mir_b_jmp_enter(&fn->b, join);
  return mir_b_use_var(&fn->b, either);
}

MirValue fn_lower_or_null(LowerFn *fn, const MsExpr *expr, LowerWant want) {
  const MirTy result_ty = fn_type(fn, ms_facts_type(fn->facts, expr->id));
  const MsExpr *named = expr->u.bin.left;
  const bool unwrapped = want == LW_MOVE && named->kind == MS_E_UNARY && named->op == MS_U_TRY;
  const bool nullable_view = want == LW_BORROW && expr->u.bin.right->kind == MS_E_NAME &&
                             ms_facts_type(fn->facts, expr->id) == ms_facts_type(fn->facts, named->id);
  const bool never_rhs = ms_ty_is(&fn->cx->program->types, ms_facts_type(fn->facts, expr->u.bin.right->id), MS_BUILTIN_Never);
  const bool probe_view = fn->or_view == expr && never_rhs;
  const bool moving = !nullable_view && !probe_view &&
                      (unwrapped || (named->kind == MS_E_CALL && ms_facts_use(fn->facts, named->id) == MS_USE_MOVE) ||
                       (named->kind == MS_E_NAME &&
                        (fn->narrow_take == expr || ms_facts_use(fn->facts, named->id) == MS_USE_MOVE ||
                         ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE ||
                         (fn->facts->last != NULL && fn->facts->last[named->id] != 0))));
  const bool entry_read = want == LW_BORROW && !moving && named->kind == MS_E_CALL &&
                          ms_own_native_get(fn->cx->program, fn->facts, named) == MS_NATIVE_GET_MAP;
  const MsTy answered = entry_read ? ms_facts_type(fn->facts, named->id) : MS_TY_NONE;
  const bool plain_entry = entry_read && ms_ty_arg_count(&fn->cx->program->types, answered) == 1;
  const MirValue entry = plain_entry ? fn_map_entry_view(fn, named) : MIR_NONE;
  const MirValue left = entry != MIR_NONE ? entry : fn_expr(fn, named, moving ? LW_MOVE : LW_BORROW);
  if (left == MIR_NONE || result_ty == MIR_VOID) {
    return MIR_NONE;
  }
  const MirTy opt_ty = mir_b_ty(&fn->b, left);
  const bool fresh_left = entry == MIR_NONE &&
                          (fn_fresh_owner(fn, left) ||
                           (named->kind == MS_E_CALL && !fn_call_views_argument(fn, named) && fn_owns_result(fn, left)));
  const MirVar result = mir_b_declare_var(&fn->b, result_ty, MM_MOVE);
  const MirValue present = mir_b_opt_is_some(&fn->b, left);
  const MirBlock some_block = mir_b_new_block(&fn->b);
  const MirBlock null_block = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  mir_b_cond_enter(&fn->b, present, some_block, null_block);
  const bool place = named->kind == MS_E_NAME || named->kind == MS_E_MEMBER || named->kind == MS_E_INDEX;
  const bool owns = (fresh_left && (named->kind != MS_E_NAME || moving)) || (named->kind == MS_E_CALL && moving) ||
                    (!place && named->kind != MS_E_CALL && fresh_left);
  const bool view_only = !owns && (fn->or_view == expr || want == LW_BORROW) && never_rhs &&
                         ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE;
  if (!owns && !view_only && want == LW_BORROW && !never_rhs && mir_ty_data(fn->cx->module, opt_ty)->elem == result_ty &&
      mir_needs_drop(fn->cx->module, result_ty) && !ms_check_holds_resource(fn->cx->program, ms_facts_type(fn->facts, expr->id))) {
    return lower_or_view(fn, expr, left, present, opt_ty, result_ty, some_block, null_block, join);
  }
  if (!view_only && want == LW_BORROW && !never_rhs && result_ty == opt_ty && mir_needs_drop(fn->cx->module, opt_ty) &&
      expr->u.bin.right->kind == MS_E_NAME) {
    return lower_or_nullable_view(fn, expr, left, opt_ty, null_block, join);
  }
  MirTy payload_ty = MIR_VOID;
  MirValue payload;
  if (owns) {
    payload = fn_take_payload(fn, left, &payload_ty);
  } else {
    payload_ty = mir_ty_data(fn->cx->module, opt_ty)->elem;
    payload = mir_b_opt_get(&fn->b, left, payload_ty);
    if (mir_needs_drop(fn->cx->module, payload_ty) && !view_only) {
      payload = fn_implicit_clone(fn, payload, true);
      if (payload == MIR_NONE) {
        return MIR_NONE;
      }
    }
  }
  if (mir_b_ty(&fn->b, payload) != result_ty) {
    payload = mir_b_opt_some(&fn->b, payload, result_ty);
  }
  if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, payload)) && !view_only) {
    mir_b_disown(&fn->b, payload);
  }
  mir_b_def_var(&fn->b, result, payload);
  mir_b_jmp(&fn->b, join);
  mir_b_switch_to(&fn->b, null_block);
  (void)fn_scope_begin(fn);
  const bool saved_temps = fn->temps;
  fn->temps = saved_temps || fn_expr_has_temporary(fn, expr->u.bin.right);
  MirValue other = fn_expr(fn, expr->u.bin.right, LW_MOVE);
  fn->temps = saved_temps;
  if (fn->terminated) {
    fn->nopen--;
    fn->terminated = false;
    mir_b_enter(&fn->b, join);
    const MirValue only = mir_b_use_var(&fn->b, result);
    if (!view_only) {
      fn_own_if_drop(fn, only);
    }
    return only;
  }
  if (other == MIR_NONE) {
    return MIR_NONE;
  }
  if (mir_b_ty(&fn->b, other) != result_ty) {
    other = mir_b_opt_some(&fn->b, other, result_ty);
  }
  if (mir_needs_drop(fn->cx->module, mir_b_ty(&fn->b, other))) {
    mir_b_disown(&fn->b, other);
  }
  mir_b_def_var(&fn->b, result, other);
  fn_scope_end(fn);
  mir_b_jmp_enter(&fn->b, join);
  const MirValue joined = mir_b_use_var(&fn->b, result);
  fn_own_if_drop(fn, joined);
  return joined;
}

MirValue fn_lower_logical(LowerFn *fn, const MsExpr *expr) {
  const bool is_and = expr->op == MS_B_AND;
  const MirValue left = fn_expr(fn, expr->u.bin.left, LW_BORROW);
  if (left == MIR_NONE) {
    return MIR_NONE;
  }
  const MirBlock rhs = mir_b_new_block(&fn->b);
  const MirBlock decided = mir_b_new_block(&fn->b);
  const MirBlock join = mir_b_new_block(&fn->b);
  const MirValue result = mir_b_add_block_param(&fn->b, join, MIR_BOOL, MM_BORROW);
  mir_b_cond_seal(&fn->b, left, is_and ? rhs : decided, is_and ? decided : rhs);
  mir_b_switch_to(&fn->b, decided);
  const MirValue known = mir_b_bconst(&fn->b, !is_and);
  mir_b_br(&fn->b, join, &known, 1);
  mir_b_switch_to(&fn->b, rhs);
  (void)fn_scope_begin(fn);
  const bool saved_temps = fn->temps;
  fn->temps = saved_temps || fn_expr_has_temporary(fn, expr->u.bin.right);
  const MirValue right = fn_expr(fn, expr->u.bin.right, LW_BORROW);
  fn->temps = saved_temps;
  fn_scope_end(fn);
  if (right == MIR_NONE) {
    return MIR_NONE;
  }
  mir_b_br(&fn->b, join, &right, 1);
  mir_b_enter(&fn->b, join);
  return result;
}

static bool holds_payload(LowerFn *fn, MirValue value) {
  const MirTy ty = mir_b_ty(&fn->b, value);
  uint32_t alt = 0;
  if (mir_ty_data(fn->cx->module, ty)->kind == MK_OPT || result_def(fn, ty, &alt) != NULL) {
    return true;
  }
  return fn_fail(fn, "`if` with a binding tests a nullable or a Result");
}

MirValue fn_iflet_test(LowerFn *fn, MirValue value) {
  if (!holds_payload(fn, value)) {
    return MIR_NONE;
  }
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, value));
  if (data->kind == MK_OPT) {
    return mir_b_opt_is_some(&fn->b, value);
  }
  const MirValue tag = mir_b_alt_tag(&fn->b, value);
  return mir_b_icmp(&fn->b, MCC_EQ, tag, mir_b_iconst(&fn->b, OK_CASE));
}

bool fn_iflet_owns(LowerFn *fn, const MsStmt *stmt) {
  const MsExpr *cond = stmt->u.branch.cond;
  const bool tried_call = cond->kind == MS_E_UNARY && cond->op == MS_U_TRY && cond->u.bin.left->kind == MS_E_CALL;
  const bool fresh = cond->kind == MS_E_CALL || tried_call ||
                     (cond->kind == MS_E_NAME && (ms_facts_use(fn->facts, cond->id) == MS_USE_MOVE ||
                                                  (fn->facts->last != NULL && fn->facts->last[cond->id] != 0)));
  const bool writes_back = stmt->u.branch.is_mutable && cond->kind != MS_E_CALL;
  return fresh && !writes_back && stmt->u.branch.binding->kind == MS_P_NAME;
}

MirValue fn_take_payload(LowerFn *fn, MirValue value, MirTy *ty) {
  const MirTyData *data = mir_ty_data(fn->cx->module, mir_b_ty(&fn->b, value));
  mir_b_disown(&fn->b, value);
  if (data->kind == MK_OPT) {
    *ty = data->elem;
    return mir_b_opt_unbox(&fn->b, value, *ty);
  }
  *ty = fn->cx->module->alts.ptr[data->id].cases[OK_CASE].fields[0].ty;
  const MirValue payload = mir_b_alt_take(&fn->b, value, data->id, OK_CASE, 0, *ty);
  mir_b_alt_release(&fn->b, value, data->id, OK_CASE, 1);
  return payload;
}

static bool bind_local_value(LowerFn *fn, uint32_t local, MirTy ty, MirValue value, bool owns) {
  if (mir_needs_drop(fn->cx->module, ty)) {
    if (owns) {
      fn_own(fn, fn_scope(fn), value);
    }
    if (fn->local_owns != NULL && local < fn->nvars) {
      fn->local_owns[local] = owns ? 1 : 2;
    }
  }
  mir_b_def_var(&fn->b, fn_local(fn, local, ty), value);
  return !fn->failed;
}

bool fn_iflet_bind(LowerFn *fn, const MsPattern *pattern, MirValue value, bool owns) {
  const MsRef *ref = ms_facts_ref(fn->facts, pattern->id);
  if (pattern->kind != MS_P_NAME || ref == NULL || ref->kind != MS_REF_LOCAL) {
    return fn_fail(fn, "only a name can be bound by `if` for now");
  }
  const MirModule *module = fn->cx->module;
  const MirTyData *data = mir_ty_data(module, mir_b_ty(&fn->b, value));
  const MirTy value_ty = mir_b_ty(&fn->b, value);
  const MsTy bound = ms_facts_type(fn->facts, pattern->id);
  if (data->kind == MK_OPT && bound != MS_TY_NONE && fn_type(fn, bound) == value_ty) {
    if (owns) {
      mir_b_disown(&fn->b, value);
    }
    return bind_local_value(fn, ref->local, value_ty, value, owns);
  }
  if (owns && !fn_owns_result(fn, value)) {
    owns = false;
  }
  MirTy ty = MIR_VOID;
  if (owns) {
    const MirValue payload = fn_take_payload(fn, value, &ty);
    const MsTy checked = ms_facts_type(fn->facts, pattern->id);
    const MsCloser *closer = ms_facts_closer(fn->facts, pattern->id);
    if (fn_closer_for(fn, closer, checked)) {
      return fn_bind_closing(fn, ref->local, checked, payload, closer != NULL && (closer->flags & MS_CLOSER_VAR) != 0);
    }
    return bind_local_value(fn, ref->local, ty, payload, true);
  }
  MirValue payload = MIR_NONE;
  if (data->kind == MK_OPT) {
    ty = data->elem;
    payload = mir_b_opt_get(&fn->b, value, ty);
  } else {
    const MirCaseDef *ok = &module->alts.ptr[data->id].cases[OK_CASE];
    ty = ok->nfields > 0 ? ok->fields[0].ty : MIR_VOID;
    payload = mir_b_alt_get(&fn->b, value, data->id, OK_CASE, 0, ty);
  }
  return bind_local_value(fn, ref->local, ty, payload, false);
}

bool fn_probe_parts(const LowerFn *fn, const MsStmt *stmt, MsExpr **left, MsExpr **index) {
  return ms_own_probe_parts(fn->cx->program, fn->facts, stmt, left, index);
}

bool fn_probe_begin(LowerFn *fn, const MsStmt *stmt, MirValue *cond, MirValue *address, MirTy *ty) {
  MsExpr *left = NULL;
  MsExpr *index = NULL;
  if (!fn_probe_parts(fn, stmt, &left, &index)) {
    return fn_fail(fn, "this bracket is not an index");
  }
  const MirValue container = fn_expr(fn, left, LW_BORROW);
  if (container == MIR_NONE) {
    return false;
  }
  *address = fn_entry_address(fn, container, index, ty);
  if (*address == MIR_NONE) {
    return false;
  }
  const MirValue absent = mir_b_ptr_is_null(&fn->b, *address);
  *cond = mir_b_not(&fn->b, absent);
  return true;
}

bool fn_probe_bind(LowerFn *fn, const MsStmt *stmt, MirValue address, MirTy ty) {
  const MsRef *ref = ms_facts_ref(fn->facts, stmt->u.branch.binding->id);
  if (stmt->u.branch.binding->kind != MS_P_NAME || ref == NULL || ref->kind != MS_REF_LOCAL) {
    return fn_fail(fn, "only a name can be bound by `if` for now");
  }
  const MirVar var = fn_local(fn, ref->local, ty);
  const MirValue value = mir_b_load_or_take(&fn->b, address, ty, mir_needs_drop(fn->cx->module, ty));
  mir_b_def_var(&fn->b, var, value);
  fn->writebacks = fn_grow(fn, fn->writebacks, &fn->writebacks_cap, fn->nwritebacks, sizeof(LowerWriteback));
  fn->writebacks[fn->nwritebacks++] = (LowerWriteback){.var = var, .address = address, .ty = ty, .depth = fn->nopen, .env = fn->nouter};
  return !fn->failed;
}

bool fn_lend_writeback(LowerFn *fn, VarSlot *lent) {
  fn->writebacks = fn_grow(fn, fn->writebacks, &fn->writebacks_cap, fn->nwritebacks, sizeof(LowerWriteback));
  fn->writebacks[fn->nwritebacks++] = (LowerWriteback){.depth = fn->nopen, .env = fn->nouter, .lent = lent};
  return true;
}

static void put_writeback_here(LowerFn *fn, const LowerWriteback *back) {
  if (back->lent != NULL) {
    (void)fn_var_slots_back(fn, back->lent, 1);
    return;
  }
  mir_b_store_or_put(&fn->b, back->address, mir_b_use_var(&fn->b, back->var),
                     mir_needs_drop(fn->cx->module, back->ty));
}

static void put_writeback(LowerFn *fn, const LowerWriteback *back) {
  if (back->env == fn->nouter) {
    put_writeback_here(fn, back);
    return;
  }
  const LowerOuterEnv inner = fn_env_capture(fn);
  fn_env_install(fn, &fn->outer[back->env]);
  put_writeback_here(fn, back);
  fn_env_install(fn, &inner);
}

void fn_writebacks_put(LowerFn *fn, uint32_t keep) {
  for (uint32_t at = fn->nwritebacks; at > 0; at--) {
    if (fn->writebacks[at - 1].depth > keep) {
      put_writeback(fn, &fn->writebacks[at - 1]);
    }
  }
}

void fn_probe_end(LowerFn *fn, bool falls_out) {
  const LowerWriteback *back = &fn->writebacks[--fn->nwritebacks];
  if (falls_out) {
    put_writeback(fn, back);
  }
}
