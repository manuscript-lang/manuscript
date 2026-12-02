import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ownership from "./check.ms",
	check_ast from "@hir/check.ms",
	build_line_table from "@syntax/diag.ms",
	parse from "@syntax/parser.ms",
)

test "allows copyable scalars and elaborates exit drop for owned String" {
	src := """
		fn f() String {
			a := 10
			b := a
			c := a + b
			s := "hello"
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?

	// `s` was moved by `return s`, so exit_drops is empty.
	expect_equal(own.funcs[0].exit_drops.length(), 0)?
}

test "rejects use-after-move of owned String" {
	src := """
		fn bad() String {
			s := "hello"
			t := s
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "elaborates overwrite drop on var String reassignment" {
	src := """
		fn reassign() String {
			var s = "first"
			s = "second"
			return s
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[0].overwrite_drops.length(), 1)?
}

test "detects branch-conditional move and sets drop flag" {
	src := """
		fn branch(cond Bool) Void {
			s := "hello"
			if cond {
				t := s
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
	expect_equal(own.funcs[0].exit_drops.length(), 2)?
	expect_true(own.funcs[0].exit_drops[0].conditional)?
	expect_true(own.funcs[0].exit_drops[1].conditional)?
}

test "rejects loop-carried move of outer owned String" {
	src := """
		fn bad_loop(n Int) Void {
			s := "hello"
			var i = 0
			while i < n {
				t := s
				i += 1
			}
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "a move parameter takes its argument and rejects a later use" {
	src := """
		fn eat(move text String) Int {
			return text.length()
		}

		fn bad() Int {
			s := "hello"
			n := eat(s)
			print(s)
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 1)?
}

test "a borrowing parameter leaves its argument usable" {
	src := """
		fn peek(text String) Int {
			return text.length()
		}

		fn ok() Int {
			s := "hello"
			n := peek(s)
			print(s)
			return n
		}
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir)
	expect_equal(own.diags.length(), 0)?
}

test "a use after a move is reported at the move and names the later use" {
	src := "fn bad() String {\n\ts := \"a\"\n\tt := s\n\treturn s\n}\n"
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.length(), 0)?

	own := check_ownership(hir, [build_line_table(src)])
	expect_equal(own.diags.length(), 1)?
	expect_equal(
		own.diags[0].message,
		"`s` is moved here but used again at 4:12; a value has one owner, so move it only at its last use, or pass `s.clone()` if the original is still needed",
	)?
}
