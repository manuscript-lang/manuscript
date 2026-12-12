// Bitwise operators over the integer types, as C lowers them (lower_native.c): the
// 64-bit scalar instructions on the operands widened to Int, then a wrapping cast back
// to the operand's type. A shift count below zero panics, and a count past 63 leaves 0
// (or the sign for `>>` of a negative value).
import (
	Checker from "./check_state.ms",
	HIR_NONE,
	HK_CAST,
	HK_CMP_GT,
	HK_CMP_LT,
	HK_IF,
	HK_INT_TO_STR,
	HK_LOCAL_DEF,
	HK_LOCAL_GET,
	HK_STR_CONCAT,
	PURITY_PARTIAL from "./hir.ms",
	TY_BOOL,
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_STRING,
	TY_UINT16,
	TY_UINT32,
	TY_UINT8,
	TY_VOID,
	is_int_type,
	is_unsigned_int from "./types.ms",
	type_show from "./type_show.ms",
	BOP_BITAND,
	BOP_BITOR,
	BOP_BITXOR,
	BOP_SHL,
	BOP_SHR,
	BOP_USHR from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

// Whether a binary operator is a shift.
export fn is_shift_op(op UInt32) Bool => op == BOP_SHL or op == BOP_SHR or op == BOP_USHR

// Whether a binary operator is one of the bitwise operators.
export fn is_bitwise_op(op UInt32) Bool => op >= BOP_BITAND and op <= BOP_USHR

fn unsigned_twin(ty UInt32) UInt32 {
	if ty == TY_INT8 { return TY_UINT8 }
	if ty == TY_INT16 { return TY_UINT16 }
	if ty == TY_INT32 { return TY_UINT32 }

	return ty
}

// `value` as an Int. A logical shift reads the bits of the operand's own width, so a
// narrow signed operand is first read as its unsigned twin.
fn widen(var cx &Checker, value, ty UInt32, logical Bool, span Span) UInt32 {
	var from = value

	if logical and ty != TY_INT and not is_unsigned_int(ty) {
		twin := unsigned_twin(ty)
		if twin != ty { from = cx.hir.add_node(HK_CAST, twin, value, 0, span.clone()) }
	}

	if ty == TY_INT { return from }

	return cx.hir.add_node(HK_CAST, TY_INT, from, 0, span)
}

// The Int `value` as a `ty`, wrapping what does not fit.
fn narrow(var cx &Checker, value, ty UInt32, span Span) UInt32 {
	if ty == TY_INT { return value }

	return cx.hir.add_node(HK_CAST, ty, value, 0, span)
}

fn scalar(var cx &Checker, name &String, a, b UInt32, span Span) UInt32 {
	saved := cx.current_purity
	call := cx.extern_runtime_call(name, [TY_INT, TY_INT], TY_INT, [a, b], span)
	cx.current_purity = saved
	return call
}

fn report_not_integer(var cx &Checker, op UInt32, ty UInt32, span Span) Bool {
	if is_int_type(ty) { return false }

	if not cx.has_error_ty(ty) {
		cx.report(
			span, "MS3000",
			f"bitwise {op_text(op)} requires integer operands, found {type_show(cx.hir, ty)}; Float, Decimal and BigInt have no bitwise operators"
		)
	}
	return true
}

fn op_text(op UInt32) String {
	if op == BOP_BITAND { return "&" }
	if op == BOP_BITOR { return "|" }
	if op == BOP_BITXOR { return "^" }
	if op == BOP_SHL { return "<<" }
	if op == BOP_SHR { return ">>" }
	if op == BOP_USHR { return ">>>" }

	return "~"
}

// `lhs op rhs` for `&`, `|` and `^` over operands of one integer type.
fn emit_logic(var cx &Checker, op, lhs, rhs, ty UInt32, span Span) UInt32 {
	name := if op == BOP_BITAND {
		"msrt_bits_bit_and"
	} else if op == BOP_BITOR {
		"msrt_bits_bit_or"
	} else {
		"msrt_bits_bit_xor"
	}
	wide := scalar(cx, name, widen(cx, lhs, ty, false, span.clone()), widen(cx, rhs, ty, false, span.clone()), span.clone())
	return narrow(cx, wide, ty, span)
}

fn local_get(var cx &Checker, id, ty UInt32, span Span) UInt32 {
	return cx.hir.add_node(HK_LOCAL_GET, ty, id, 0, span)
}

fn if_expr(var cx &Checker, ty, cond, then_h, else_h UInt32, span Span) UInt32 {
	ex := cx.hir.push_extra(then_h)
	void cx.hir.push_extra(else_h)
	return cx.hir.add_node(HK_IF, ty, cond, ex, span)
}

// `lhs << rhs`, `lhs >> rhs` and `lhs >>> rhs`: the count is an Int.
fn emit_shift(var cx &Checker, op, lhs, rhs, ty UInt32, span Span) UInt32 {
	tag_n := cx.hir.tags.length()
	count_id := cx.declare_compiler(f"__sh_c_{tag_n}", TY_INT, false)
	value_id := cx.declare_compiler(f"__sh_v_{tag_n}", ty, false)
	d_value := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, value_id, lhs, span.clone())
	d_count := cx.hir.add_node(HK_LOCAL_DEF, TY_VOID, count_id, rhs, span.clone())

	zero := cx.emit_int_lit(TY_INT, 0, span.clone())
	count_a := local_get(cx, count_id, TY_INT, span.clone())
	count_b := local_get(cx, count_id, TY_INT, span.clone())
	negative := cx.hir.add_node(HK_CMP_LT, TY_BOOL, count_a, zero, span.clone())
	shown := cx.hir.add_node(HK_INT_TO_STR, TY_STRING, count_b, 0, span.clone())
	prefix := cx.emit_str_lit("shift count must not be negative, found ", span.clone())
	message := cx.hir.add_node(HK_STR_CONCAT, TY_STRING, prefix, shown, span.clone())
	saved := cx.current_purity
	panic_h := cx.panic_call(message, span.clone())
	cx.current_purity = saved
	cx.bump_purity(PURITY_PARTIAL)
	check := if_expr(cx, TY_VOID, negative, panic_h, HIR_NONE, span.clone())

	logical := op == BOP_USHR or (op == BOP_SHR and is_unsigned_int(ty))
	wide_value := widen(cx, local_get(cx, value_id, ty, span.clone()), ty, logical, span.clone())
	limit := cx.emit_int_lit(TY_INT, 63, span.clone())
	count_c := local_get(cx, count_id, TY_INT, span.clone())
	past := cx.hir.add_node(HK_CMP_GT, TY_BOOL, count_c, limit, span.clone())
	var result = HIR_NONE

	if op == BOP_SHR and not is_unsigned_int(ty) {
		cap := cx.emit_int_lit(TY_INT, 63, span.clone())
		clamped := if_expr(cx, TY_INT, past, cap, local_get(cx, count_id, TY_INT, span.clone()), span.clone())
		result = scalar(cx, "msrt_bits_shift_right", wide_value, clamped, span.clone())
	} else {
		name := if op == BOP_SHL { "msrt_bits_shift_left" } else { "msrt_bits_shift_right_unsigned" }
		shifted := scalar(cx, name, wide_value, local_get(cx, count_id, TY_INT, span.clone()), span.clone())
		none := cx.emit_int_lit(TY_INT, 0, span.clone())
		result = if_expr(cx, TY_INT, past, none, shifted, span.clone())
	}

	answer := narrow(cx, result, ty, span.clone())
	return cx.emit_block_expr(ty, [d_value, d_count, check, answer], span)
}

// `lhs op rhs` for a bitwise operator, or an error node when an operand is not an
// integer or the operand types differ.
export fn emit_bitwise_op(var cx &Checker, op, lhs, rhs UInt32, span Span) UInt32 {
	lty := cx.hir.ty(lhs)
	rty := cx.hir.ty(rhs)

	if cx.has_error_ty(lty) or cx.has_error_ty(rty) { return emit_error(cx, span) }
	if report_not_integer(cx, op, lty, span.clone()) { return emit_error(cx, span) }

	if is_shift_op(op) {
		if rty != TY_INT {
			cx.report(
				span.clone(), "MS3000",
				f"the count of a '{op_text(op)}' shift is an Int, found {type_show(cx.hir, rty)}; convert the count to an Int first"
			)
			return emit_error(cx, span)
		}
		return emit_shift(cx, op, lhs, rhs, lty, span)
	}

	if report_not_integer(cx, op, rty, span.clone()) { return emit_error(cx, span) }

	if lty != rty {
		cx.report(
			span.clone(), "MS3000",
			f"operator operands require the same independently known type, found {type_show(cx.hir, lty)} {op_text(op)} {type_show(cx.hir, rty)}; convert one side so both have one type"
		)
		return emit_error(cx, span)
	}

	return emit_logic(cx, op, lhs, rhs, lty, span)
}

fn emit_error(var cx &Checker, span Span) UInt32 {
	return cx.emit_int_lit(TY_INT, 0, span)
}

// `~operand`.
export fn emit_bitwise_not(var cx &Checker, operand UInt32, span Span) UInt32 {
	ty := cx.hir.ty(operand)
	if cx.has_error_ty(ty) { return operand }
	if report_not_integer(cx, 0, ty, span.clone()) { return operand }

	ones := cx.emit_int_lit(TY_INT, -1, span.clone())
	wide := scalar(cx, "msrt_bits_bit_xor", widen(cx, operand, ty, false, span.clone()), ones, span.clone())
	return narrow(cx, wide, ty, span)
}
