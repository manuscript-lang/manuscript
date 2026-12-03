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
	UOP_NEG
) from "@syntax/ast.ms"

export fn eval_const_int(ast Ast, node UInt32) Int? {
	if node == AST_NONE { return null }
	if ast.tag(node) == NK_INT_LIT { return ast.ints[ast.lhs(node).to_int()] }

	if ast.tag(node) == NK_UNARY and ast.lhs(node) == UOP_NEG {
		inner := eval_const_int(ast, ast.rhs(node))
		if inner != null { return -inner }
	}

	if ast.tag(node) == NK_BINARY {
		op := ast.lhs(node)
		ex := ast.rhs(node).to_int()
		lv := eval_const_int(ast, ast.extra[ex])
		rv := eval_const_int(ast, ast.extra[ex + 1])

		if lv != null and rv != null {
			if op == BOP_ADD { return lv + rv }
			if op == BOP_SUB { return lv - rv }
			if op == BOP_MUL { return lv * rv }
			if op == BOP_DIV and rv != 0 { return lv / rv }
			if op == BOP_MOD and rv != 0 { return lv % rv }
		}
	}

	return null
}
