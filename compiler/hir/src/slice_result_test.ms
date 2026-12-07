import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	has_normalized_slice_block from "./slice_result_support.ms",
	parse from "@syntax/parser.ms",
)

test "emit_slice_result normalizes negative bounds for List.slice" {
	src := """
		fn f(hold values List[Int]) List[Int]! {
			return values.slice(-2, 6)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?
	expect_true(has_normalized_slice_block(hir))?
}
