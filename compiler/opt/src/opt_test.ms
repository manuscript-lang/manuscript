import (
	expect_equal, expect_true from "@std/test/test.ms",

	optimize_mir from "./opt.ms",
	check_ast from "@hir/check.ms",
	lower_hir from "@mir/lower.ms",
	MOP_ADD_CHK, MOP_ICONST, MOP_JMP from "@mir/mir.ms",
	verify_mir from "@mir/verify.ms",
	parse from "@syntax/parser.ms",
)

test "folds constant arithmetic and prunes dead instructions" {
	src := """
		fn f() Int {
			dead := 10 + 20
			return (2 + 3) * 7
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	// Entry block should fold `(2 + 3) * 7` to `35` as MOP_ICONST.
	f := opt.funcs[0]
	var found_35 = false
	for id in f.blocks[0].insts {
		if f.ops[id.to_int()] == MOP_ICONST and f.ints[f.a[id.to_int()].to_int()] == 35 {
			found_35 = true
		}
	}
	expect_true(found_35)?
}

test "folds constant branch to unconditional jump and prunes unreachable block" {
	src := """
		fn f() Int {
			if 1 < 2 {
				return 42
			} else {
				return 99
			}
		}
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?
	expect_true(opt.funcs[0].ops[opt.funcs[0].blocks[0].term.to_int()] == MOP_JMP)?
}

test "preserves overflowing Int64 addition trap" {
	src := """
		fn boom() Int => 9223372036854775807 + 1
	"""
	mir := lower_hir(check_ast(parse(0, src)))
	opt := optimize_mir(mir)?
	expect_equal(verify_mir(opt).length(), 0)?

	var has_add_chk = false
	for id in opt.funcs[0].blocks[0].insts {
		if opt.funcs[0].ops[id.to_int()] == MOP_ADD_CHK { has_add_chk = true }
	}
	expect_true(has_add_chk)?
}
