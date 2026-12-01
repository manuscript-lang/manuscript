import (
	expect_equal, expect_true from "@std/test/test.ms",

	lower_hir from "./lower.ms",
	print_mir from "./print.ms",
	verify_mir from "./verify.ms",
	check_ast from "@hir/check.ms",
	parse from "@syntax/parser.ms",
)

test "lowers HIR to verified MIR and prints canonical text" {
	src := """
		fn add(a Int, b Int) Int => a + b

		fn main() Int {
			var acc = 0
			var i = 0
			while i < 5 {
				acc += add(i, 1)
				i += 1
			}
			return acc
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	errs := verify_mir(mir)
	expect_equal(errs.length(), 0)?

	text := print_mir(mir)
	expect_true(text.contains("add.chk"))?
	expect_true(text.contains("call @add"))?
}
