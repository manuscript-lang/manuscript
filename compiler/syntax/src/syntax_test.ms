import (
	expect_equal, expect_true from "@std/test/test.ms",

	NK_FN_DECL from "./ast.ms",
	parse from "./parser.ms",
)

test "parses arrow function and block function with control flow" {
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
	ast := parse(0, src)
	expect_equal(ast.diags.length(), 0)?
	expect_equal(ast.decls.length(), 2)?
	expect_true(ast.tag(ast.decls[0]) == NK_FN_DECL)?
	expect_true(ast.tag(ast.decls[1]) == NK_FN_DECL)?
}
