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

test "lowers for-range, break, continue, value if, and extern fn" {
	src := """
		extern fn labs(x Int) Int

		fn main() Int {
			var acc = 0
			for i in 0..10 {
				if i == 3 { continue }
				if i == 8 { break }
				acc += if i % 2 == 0 { i * 10 } else { i }
			}
			return labs(-acc)
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	mir := lower_hir(hir)
	expect_equal(verify_mir(mir).length(), 0)?
	expect_true(mir.funcs[0].is_extern)?
}

test "drops free an owned string at the end of its scope and after a read-only use" {
	src := """
		fn make(n Int) String => f"value {n} with enough text to own"

		fn main() Int {
			s := make(1)
			t := make(2)
			return s.length() + make(3).length() + t.length()
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	mir := lower_hir(hir, [], true)
	expect_equal(verify_mir(mir).length(), 0)?

	var drops = 0
	for op in mir.funcs[1].ops {
		if op == 104 { drops += 1 }
	}

	// Two owners at the return, and one temporary.
	expect_equal(drops, 3)?
}
