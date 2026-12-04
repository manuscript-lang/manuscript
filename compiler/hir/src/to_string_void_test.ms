import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	HIR_NONE, HK_BLOCK, HK_CALL, HK_EXPR_STMT, HK_RETURN, HK_STR_LIT from "./hir.ms",
	TY_STRING from "./types.ms",
	parse from "@syntax/parser.ms",
)

test "void literal to_string lowers to string literal" {
	src := """
		fn show() String {
			return void.to_string()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	body := hir.funcs[0].body
	expect_equal(hir.tag(body), HK_BLOCK)?
	expect_equal(hir.rhs(body).to_int(), 1)?

	ret := hir.extra[hir.lhs(body).to_int()]
	expect_equal(hir.tag(ret), HK_RETURN)?

	expr := hir.lhs(ret)
	expect_true(expr != HIR_NONE)?
	expect_equal(hir.tag(expr), HK_STR_LIT)?
	expect_equal(hir.ty(expr), TY_STRING)?
	expect_equal(hir.strings.get(hir.lhs(expr)), "void")?
}

test "void call to_string evaluates receiver before returning void literal" {
	src := """
		fn side_effect() Void {
			print("ran")
		}
		fn show() String => side_effect().to_string()
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	body := hir.funcs[1].body
	expect_equal(hir.tag(body), HK_BLOCK)?
	expect_equal(hir.rhs(body).to_int(), 1)?

	ret := hir.extra[hir.lhs(body).to_int()]
	expect_equal(hir.tag(ret), HK_RETURN)?

	expr := hir.lhs(ret)
	expect_true(expr != HIR_NONE)?
	expect_equal(hir.tag(expr), HK_BLOCK)?
	expect_equal(hir.ty(expr), TY_STRING)?
	expect_equal(hir.rhs(expr).to_int(), 2)?

	ex := hir.lhs(expr).to_int()
	first := hir.extra[ex]
	expect_equal(hir.tag(first), HK_EXPR_STMT)?
	expect_equal(hir.tag(hir.lhs(first)), HK_CALL)?

	second := hir.extra[ex + 1]
	expect_equal(hir.tag(second), HK_EXPR_STMT)?

	lit := hir.lhs(second)
	expect_equal(hir.tag(lit), HK_STR_LIT)?
	expect_equal(hir.ty(lit), TY_STRING)?
	expect_equal(hir.strings.get(hir.lhs(lit)), "void")?
}

test "void interpolation lowers to valid string nodes" {
	lit_src := """
		fn show() String {
			return f"{void}"
		}
	"""
	lit_hir := check_ast(parse(0, lit_src))
	expect_equal(lit_hir.diags.length(), 0)?

	lit_body := lit_hir.funcs[0].body
	lit_ret := lit_hir.extra[lit_hir.lhs(lit_body).to_int()]
	lit_expr := lit_hir.lhs(lit_ret)
	expect_true(lit_expr != HIR_NONE)?
	expect_equal(lit_hir.tag(lit_expr), HK_STR_LIT)?
	expect_equal(lit_hir.ty(lit_expr), TY_STRING)?
	expect_equal(lit_hir.strings.get(lit_hir.lhs(lit_expr)), "void")?

	src := """
		fn side_effect() Void {
			print("ran")
		}
		fn show() String => f"{void}:{side_effect()}"
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	body := hir.funcs[1].body
	ret := hir.extra[hir.lhs(body).to_int()]
	expr := hir.lhs(ret)
	expect_true(expr != HIR_NONE)?
	expect_equal(hir.ty(expr), TY_STRING)?
}
