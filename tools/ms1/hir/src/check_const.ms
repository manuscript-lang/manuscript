// Compile-time constant expression evaluation.
import (
	AST_NONE,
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
	UOP_POS
) from "@syntax/ast.ms"

export INT_MAX := 9223372036854775807
export INT_MIN := -9223372036854775807 - 1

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
export fn apply(op UInt32, a, b Int) Int? {
	if op == BOP_ADD { return if add_fits(a, b) { a + b } else { null } }
	if op == BOP_SUB { return if sub_fits(a, b) { a - b } else { null } }
	if op == BOP_MUL { return if mul_fits(a, b) { a * b } else { null } }

	if a == INT_MIN and b == -1 {
		if op == BOP_MOD { return 0 }
		return null
	}

	if op == BOP_DIV { return a / b }

	return a % b
}

export fn eval_const_int(ast Ast, node UInt32) Int? {
	if node == AST_NONE { return null }
	if ast.tag(node) == NK_INT_LIT { return ast.ints[ast.lhs(node).to_int()] }

	if ast.tag(node) == NK_UNARY and ast.lhs(node) == UOP_NEG {
		inner := eval_const_int(ast, ast.rhs(node))
		if inner != null and inner != INT_MIN { return -inner }
	}

	if ast.tag(node) == NK_UNARY and ast.lhs(node) == UOP_POS {
		return eval_const_int(ast, ast.rhs(node))
	}

	if ast.tag(node) == NK_BINARY {
		op := ast.lhs(node)
		ex := ast.rhs(node).to_int()
		lv := eval_const_int(ast, ast.extra[ex])
		rv := eval_const_int(ast, ast.extra[ex + 1])

		if lv != null and rv != null {
			if op < BOP_ADD or op > BOP_MOD { return null }
			if (op == BOP_DIV or op == BOP_MOD) and rv == 0 { return null }

			return apply(op, lv, rv)
		}
	}

	return null
}
