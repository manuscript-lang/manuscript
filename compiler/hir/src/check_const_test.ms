// ms: allow_effect std.fs.read

import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	parse from "@syntax/parser.ms",
)

fn messages(src String) List[String] {
	hir := check_ast(parse(0, src))
	return hir.diags.map(d => d.message.clone())
}

// A constant index whose arithmetic leaves 64 bits is reported as an overflow (the
// negation of the minimum Int is left to run time); the checker must not fault itself.
test "constant index arithmetic that overflows is left alone" {
	src := """
		fn main() Void {
			a := [1, 2][9223372036854775807 + 1]
			b := [1, 2][9223372036854775807 * 2]
			c := [1, 2][-9223372036854775807 - 1 - 1]
			d := [1, 2][-(-9223372036854775807 - 1)]
			void [a, b, c, d]
		}
	"""
	found := messages(src)
	expect_equal(found.length(), 3)?
	expect_true(found.all(m => m.contains("overflows Int")))?
}

test "a constant index outside a list literal is reported" {
	src := """
		fn main() Void {
			a := [1, 2][1 + 2 * 2]
			void a
		}
	"""
	expect_equal(messages(src).length(), 1)?
}
