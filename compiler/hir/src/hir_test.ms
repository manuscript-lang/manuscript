import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	PURITY_PARTIAL, PURITY_TOTAL from "./hir.ms",
	parse from "@syntax/parser.ms",
)

test "checks valid program and tracks purity in ModuleSummary" {
	src := """
		export fn id(x Int) Int => x
		export fn add(a Int, b Int) Int => a + b
		fn main() Int => add(id(10), 32)
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.funcs.length(), 3)?
	expect_equal(hir.summary.exports.length(), 2)?
	expect_true(hir.summary.exports[0].purity == PURITY_TOTAL)?
	expect_true(hir.summary.exports[1].purity == PURITY_PARTIAL)?
}

test "rejects mutation of immutable binding and type mismatch" {
	src := """
		fn bad() Int {
			x := 1
			x = 2
			return true
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 2)?
}
