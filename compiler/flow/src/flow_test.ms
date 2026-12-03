import (
	expect_equal, expect_true from "@std/test/test.ms",

	ST_LIVE, ST_MAYBE, ST_MOVED, analyze, step from "./facts.ms",
	FE_DEF, FE_END, FE_MOVE, FE_READ, build, cloned_of from "./flow.ms",
	check_ast from "@hir/check.ms",
	HirModule from "@hir/hir.ms",
	parse from "@syntax/parser.ms",
)

fn local(hir HirModule, func Int, name String) UInt32 {
	for i in 0..hir.funcs[func].local_names.length() {
		if hir.funcs[func].local_names[i] == name { return i.to_uint32() or 0 }
	}
	return 4294967295
}

test "a returned owner is moved, then its scope ends" {
	hir := check_ast(parse(0, """
	fn f() String {
		s := "hello"
		return s
	}
"""))
	expect_equal(hir.diags.length(), 0)?

	flow := build(hir, hir.funcs[0], cloned_of(hir))
	expect_equal(flow.unhandled.length(), 0)?

	s := local(hir, 0, "s")
	var kinds = List[UInt8]()
	for event in flow.blocks[0].events {
		if event.place == s { kinds.append(event.kind) }
	}
	expect_equal(kinds, [FE_DEF, FE_MOVE, FE_END])?
}
