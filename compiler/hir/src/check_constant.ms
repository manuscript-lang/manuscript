// Integer arithmetic over literals that always faults, worded as C's
// `check/operands.c`: a division by zero, or a result outside the integer type. Only
// literals and `+ - * / %` over them are folded; a named constant is not, as in C.
import (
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
	UOP_NEG from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

INT_MAX := 9223372036854775807
INT_MIN := -9223372036854775807 - 1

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

fn add_fits(a, b Int) Bool {
	if b > 0 { return a <= INT_MAX - b }
	return a >= INT_MIN - b
}

fn sub_fits(a, b Int) Bool {
	if b > 0 { return a >= INT_MIN + b }
	return a <= INT_MAX + b
}

fn mul_fits(a, b Int) Bool {
	if a == 0 or b == 0 { return true }
	if a == -1 { return b != INT_MIN }
	if b == -1 { return a != INT_MIN }
	if a > 0 and b > 0 { return a <= INT_MAX / b }
	if a > 0 { return b >= INT_MIN / a }
	if b > 0 { return a >= INT_MIN / b }

	return a >= INT_MAX / b
}

// `a op b` when it does not overflow 64 bits; null when it does. A zero divisor is the
// caller's to rule out.
fn apply(op UInt32, a, b Int) Int? {
	if op == BOP_ADD { return if add_fits(a, b) { a + b } else { null } }
	if op == BOP_SUB { return if sub_fits(a, b) { a - b } else { null } }
	if op == BOP_MUL { return if mul_fits(a, b) { a * b } else { null } }
	if a == INT_MIN and b == -1 { return null }
	if op == BOP_DIV { return a / b }

	return a % b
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
