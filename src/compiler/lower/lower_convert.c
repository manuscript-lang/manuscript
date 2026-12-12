/* compiler/lower/lower_convert.c: the conversions the checker recorded on an expression, applied in order. */
#include "compiler/lower/lower_internal.h"
#include "compiler/mir/mir_analysis.h"
#include "compiler/own/own.h"
#include "compiler/check/methods.h"

static const MsConversion *find_conversion(const MsFacts *facts, MsNode node) {
  size_t lo = 0, hi = facts->conversions.len;
  while (lo < hi) {
    const size_t mid = lo + (hi - lo) / 2;
    if (facts->conversions.ptr[mid].node < node)
      lo = mid + 1;
    else
      hi = mid;
  }
  return lo < facts->conversions.len && facts->conversions.ptr[lo].node == node ? &facts->conversions.ptr[lo] : NULL;
}

static MirValue view_as_interface(LowerFn *fn, const MsExpr *expr, const MsConversion *conv, MirValue value) {
  const uint32_t vtable = lower_vtable(fn->cx, &fn->subst, conv->from, conv->to);
  if (vtable == MIR_NONE)
    return fn_fail_val(
        fn, "a value cannot be viewed as this interface: a method of the interface has no body for its type");
  const MirImm imm = {.tag = MI_VTABLE, .a = vtable};
  const MirTy to = fn_type(fn, conv->to);
  const bool place = expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER;
  if (!place && fn->temps && fn_temp_closes(fn, conv->from) && fn_owns_result(fn, value) &&
      fn_type(fn, conv->from) == fn_val_ty(fn, value)) {
    const bool held = fn_val_drops(fn, value);
    const MirValue owned = fn_own_temporary(fn, conv->from, value);
    return held ? fn_emit1(fn, MOP_IfaceBorrow, owned, imm, to) : mir_b_emit1(&fn->b, MOP_IfaceNew, owned, imm, to);
  }
  const bool shared = place ? ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE || fn_names_borrowed_place(fn, expr)
                            : !fn_fresh_owner(fn, value);
  if (!((shared && fn_val_drops(fn, value)) || (place && fn->returns_borrow))) {
    if (fn_fresh_owner(fn, value)) mir_b_disown(&fn->b, value);
    return fn_emit1(fn, MOP_IfaceNew, value, imm, to);
  }
  if (!fn->returns_borrow) return fn_emit1(fn, MOP_IfaceBorrow, value, imm, to);
  const MirValue view = mir_b_emit1(&fn->b, MOP_IfaceNew, value, (MirImm){.tag = MI_VTABLE, .a = vtable, .b = 1}, to);
  mir_b_disown(&fn->b, view);
  return view;
}

static MirValue value_cell(LowerFn *fn, MirValue value) {
  MirBlock blk = MIR_NONE;
  const MirInst *def = mir_b_def_inst(&fn->b, value, &blk);
  if (def != NULL && def->op == MOP_ListGetU)
    return fn_emit(fn, MOP_ListAddrU, def->args, 2, mir_imm_none(), MIR_PTR);
  return mir_b_slot_with(&fn->b, fn_val_ty(fn, value), value, false);
}

static MirValue apply_conversion(LowerFn *fn, const MsExpr *expr, const MsConversion *conv, MirValue value) {
  switch (conv->kind) {
    case MS_CONV_INTERFACE_VIEW: return view_as_interface(fn, expr, conv, value);
    case MS_CONV_OPTIONAL_WRAP: {
      const MirTy to = fn_type(fn, conv->to);
      if (fn_val_ty(fn, value) == to) return value;
      const MsTy payload = ms_ty_args(&fn->cx->program->types, conv->to)[0];
      const MsTyTable *types = &fn->cx->program->types;
      if (payload != conv->from && !(fn_is_c_ptr_builtin(types, payload) && fn_is_c_ptr_builtin(types, conv->from))) {
        const MsConversion inner = {conv->node, MS_CONV_INTERFACE_VIEW, conv->from, payload};
        value = view_as_interface(fn, expr, &inner, value);
        if (value == MIR_NONE) return MIR_NONE;
        return fn_val_drops(fn, value) && !fn_fresh_owner(fn, value) ? mir_b_opt_view(&fn->b, value, to)
                                                                     : fn_opt_some(fn, value, to);
      }
      const MsRef *ref =
          expr->kind == MS_E_NAME || expr->kind == MS_E_MEMBER ? ms_facts_ref(fn->facts, expr->id) : NULL;
      /* A constant has no binding that keeps the value: a moving read already holds its own fresh copy of the static data. */
      /* A field of a temporary (`f().text`) is taken out of it, so nothing keeps it either. */
      const bool of_temporary = fn->read_moves && expr->kind == MS_E_MEMBER && (expr->u.member.left->kind == MS_E_CALL || expr->u.member.left->kind == MS_E_BINARY);
      const bool kept = ref != NULL && ref->kind != MS_REF_CASE && ref->kind != MS_REF_TYPE &&
                        ref->kind != MS_REF_CONSTANT && ms_facts_use(fn->facts, expr->id) != MS_USE_MOVE && !of_temporary;
      if (!fn_val_drops(fn, value) || (!kept && fn_fresh_owner(fn, value))) return fn_opt_some(fn, value, to);
      return mir_ty_opt_boxed(fn->cx->module, fn_val_ty(fn, value))
                 ? mir_b_emit1(&fn->b, MOP_Conv, value_cell(fn, value), mir_imm_none(), to)
                 : mir_b_opt_view(&fn->b, value, to);
    }
    case MS_CONV_NARROW: {
      const MirTy payload = fn_type(fn, conv->to);
      const MsRef *ref = fn_name_fact(fn, expr);
      const uint32_t param_at = ref != NULL ? ref->local + (fn->lambda != NULL ? 1u : 0u) : 0;
      const bool borrowed_param = ref != NULL && ref->kind == MS_REF_PARAM && param_at < fn->b.func.nparams &&
                                  fn->b.func.params[param_at].mode != MM_MOVE;
      const bool moves =
          fn->narrow_take == expr || ((ms_facts_use(fn->facts, expr->id) == MS_USE_MOVE ||
                                       (fn->read_moves && expr->kind == MS_E_NAME && fn_is_last(fn, expr->id))) &&
                                      fn_fresh_owner(fn, value));
      if (!borrowed_param && moves) {
        MirTy taken = payload;
        MirValue unboxed = value;
        if (fn_val_ty(fn, value) == payload)
          mir_b_disown(&fn->b, value);
        else
          unboxed = fn_take_payload(fn, value, &taken);
        MirVar owner = 0;
        if (expr->kind == MS_E_NAME && fn_owned_local(fn, expr, &owner) && fn->b.vars.ptr[owner].mode == MM_MOVE)
          mir_b_def_var(&fn->b, owner, mir_b_opt_none(&fn->b, fn_val_ty(fn, value)));
        if (fn->narrow_take == expr || fn_val_drops(fn, unboxed)) fn_own(fn, fn_scope(fn), unboxed);
        return unboxed;
      }
      return fn_val_ty(fn, value) == payload ? value : mir_b_opt_get(&fn->b, value, payload);
    }
    case MS_CONV_FUNCTION_VALUE: return fn_adapt_function(fn, value, fn_type(fn, conv->to), conv->to);
    case MS_CONV_UINT_INDEX: return mir_b_emit1(&fn->b, MOP_Conv, value, mir_imm_none(), MIR_INT);
    case MS_CONV_DEREF: return fn_val_kind(fn, value) == MK_REF ? mir_b_load(&fn->b, value, fn_type(fn, conv->to)) : value; /* a borrow of a text or interface is that value */
    default: return fn_fail_val(fn, "this conversion (kind %d) is not lowered yet", (int)conv->kind);
  }
}

const MsConversion *fn_conversion(const LowerFn *fn, const MsExpr *expr, MsConversionKind kind) {
  const MsConversion *conv = find_conversion(fn->facts, expr->id), *end = fn->facts->conversions.ptr + fn->facts->conversions.len;
  for (; conv != NULL && conv < end && conv->node == expr->id; conv++) if (conv->kind == kind) return conv;
  return NULL;
}

MirValue fn_convert_until(LowerFn *fn, const MsExpr *expr, MirValue value, const MsConversion *stop) {
  const MsConversion *conv = find_conversion(fn->facts, expr->id), *end = fn->facts->conversions.ptr + fn->facts->conversions.len;
  if (conv == NULL || value == MIR_NONE) return value;
  const bool chain = conv->kind == MS_CONV_NARROW || conv->kind == MS_CONV_DEREF; /* a read first, then what its reader needs */
  for (const MsConversion *at = conv; at < end && at->node == expr->id && at != stop && value != MIR_NONE && (at == conv || chain); at++)
    value = apply_conversion(fn, expr, at, value);
  return value;
}

MsTy fn_read_type(const LowerFn *fn, const MsExpr *expr) {
  const MsConversion *conv = find_conversion(fn->facts, expr->id);
  if (conv == NULL || conv->kind != MS_CONV_NARROW) return ms_facts_type(fn->facts, expr->id);
  const MsConversion *read = fn_conversion(fn, expr, MS_CONV_DEREF);
  return read != NULL ? read->to : conv->to;
}
