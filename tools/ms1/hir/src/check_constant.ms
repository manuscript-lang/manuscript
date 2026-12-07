// Integer arithmetic over literals that always faults, worded as C's
// `check/operands.c`: a division by zero, or a result outside the integer type. Only
// literals and `+ - * / %` over them are folded; a named constant is not, as in C.
import (
	INT_MAX, INT_MIN, apply from "./check_const.ms",
	Checker from "./check_state.ms",
	type_show from "./type_show.ms",
	TY_INT,
	TY_INT16,
	TY_INT32,
	TY_INT8,
	TY_UINT16,
	TY_UINT32,
	TY_UINT8 from "./types.ms",
	Ast,
	BOP_ADD,
	BOP_DIV,
	BOP_MOD,
	BOP_MUL,
	BOP_SUB,
	NK_BINARY,
	NK_INT_LIT,
	NK_UNARY,
	UOP_NEG,
	UOP_POS from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

type Bounds {
	low, high Int
}

// The inclusive bounds of an integer type, or null for one not folded (UInt64).
fn int_bounds(ty UInt32) Bounds? {
	if ty == TY_INT { return Bounds(INT_MIN, INT_MAX) }
	if ty == TY_INT8 { return Bounds(-128, 127) }
	if ty == TY_INT16 { return Bounds(-32768, 32767) }
	if ty == TY_INT32 { return Bounds(-2147483648, 2147483647) }
	if ty == TY_UINT8 { return Bounds(0, 255) }
	if ty == TY_UINT16 { return Bounds(0, 65535) }
	if ty == TY_UINT32 { return Bounds(0, 4294967295) }

	return null
}

// The value of an integer expression built from literals and `+ - * / %`, or null when
// an operand is not constant, a division is by zero, or an intermediate leaves the
// range.
fn fold(ast Ast, node UInt32, range Bounds) Int? {
	tag := ast.tag(node)

	if tag == NK_INT_LIT {
		value := ast.ints[ast.lhs(node).to_int()]
		return if value >= range.low and value <= range.high { value } else { null }
	}

	if tag == NK_UNARY {
		if ast.lhs(node) == UOP_POS { return fold(ast, ast.rhs(node), range) }
		if ast.lhs(node) != UOP_NEG { return null }

		inner := fold(ast, ast.rhs(node), range)
		if inner == null or inner == INT_MIN { return null }

		value := 0 - inner
		return if value >= range.low and value <= range.high { value } else { null }
	}

	if tag != NK_BINARY { return null }

	op := ast.lhs(node)
	if op < BOP_ADD or op > BOP_MOD { return null }

	ex := ast.rhs(node).to_int()
	a := fold(ast, ast.extra[ex], range)
	b := fold(ast, ast.extra[ex + 1], range)
	if a == null or b == null { return null }
	if (op == BOP_DIV or op == BOP_MOD) and b == 0 { return null }

	value := apply(op, a, b)
	if value == null { return null }

	return if value >= range.low and value <= range.high { value } else { null }
}

fn operator_text(op UInt32) String {
	if op == BOP_ADD { return "+" }
	if op == BOP_SUB { return "-" }
	if op == BOP_MUL { return "*" }
	if op == BOP_DIV { return "/" }

	return "%"
}

// Reports a division by a constant zero, or a constant result that leaves `ty`.
export fn report_constant_arithmetic(
	var cx Checker,
	ast Ast,
	node,
	ty UInt32,
	move at Span,
) Void {
	range := int_bounds(ty)
	if range == null { return }

	op := ast.lhs(node)
	if op < BOP_ADD or op > BOP_MOD { return }

	ex := ast.rhs(node).to_int()
	right := ast.extra[ex + 1]

	if op == BOP_DIV or op == BOP_MOD {
		divisor := fold(ast, right, range)

		if divisor != null and divisor == 0 {
			cx.report(
				at,
				"MS3000",
				"division by zero always faults; guard the divisor or use a nonzero constant",
			)
			return
		}
	}

	a := fold(ast, ast.extra[ex], range)
	b := fold(ast, right, range)
	if a == null or b == null { return }
	if (op == BOP_DIV or op == BOP_MOD) and b == 0 { return }

	value := apply(op, a, b)
	if value != null and value >= range.low and value <= range.high { return }

	cx.report(
		at,
		"MS3000",
		f"{a} {operator_text(op)} {b} overflows {type_show(cx.hir, ty)} and always faults; use a smaller value or a wider type such as BigInt",
	)
}
