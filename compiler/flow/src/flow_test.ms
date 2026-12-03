import (
	expect_equal from "@std/test/test.ms",

	ST_LIVE, ST_MAYBE, ST_MOVED, analyze, step, unusable from "./facts.ms",
	FE_DEF, FE_END, FE_MOVE, Flow, build, cloned_of from "./flow.ms",
	check_ast from "@hir/check.ms",
	HirModule from "@hir/hir.ms",
	parse from "@syntax/parser.ms",
)

fn checked(src String) HirModule {
	return check_ast(parse(0, src))
}

fn local(hir HirModule, func Int, name String) UInt32 {
	for i in 0..hir.funcs[func].local_names.length() {
		if hir.funcs[func].local_names[i] == name { return i.to_uint32() or 0 }
	}
	return 4294967295
}

// The state of `place` after the events of every block that returns, joined.
fn state_at_exit(flow Flow, place UInt32) UInt8 {
	facts := analyze(flow)
	var joined = ST_MOVED
	var first = true

	for b in 0..flow.blocks.length() {
		if facts.entry[b].is_empty() { continue }

		var state = facts.entry[b].clone()

		for event in flow.blocks[b].events {
			if event.kind == FE_END and event.place == place { continue }

			step(flow, state, event)
		}

		returns := flow.blocks[b].succs.contains(1)

		if returns and first {
			joined = state[place.to_int()]
			first = false
		} else if returns and joined != state[place.to_int()] {
			joined = ST_MAYBE
		}
	}

	return joined
}

test "a returned owner is defined, moved, then its scope ends" {
	hir := checked("""
	fn f() String {
		s := "hello"
		return s
	}
""")
	flow := build(hir, hir.funcs[0], cloned_of(hir))
	expect_equal(flow.unhandled.length(), 0)?

	s := local(hir, 0, "s")
	var kinds = List[UInt8]()
	for event in flow.blocks[0].events {
		if event.place == s { kinds.append(event.kind) }
	}
	expect_equal(kinds, [FE_DEF, FE_MOVE, FE_END])?
}

test "an owner moved on one branch is maybe moved after the join" {
	hir := checked("""
	fn eat(move text String) Int {
		return text.length()
	}

	fn f(c Bool) Int {
		s := "hello"
		if c {
			n := eat(s)
		}
		return 0
	}
""")
	flow := build(hir, hir.funcs[1], cloned_of(hir))
	expect_equal(flow.unhandled.length(), 0)?
	expect_equal(state_at_exit(flow, local(hir, 1, "s")), ST_MAYBE)?
}

test "an owner moved on every path is moved at exit" {
	hir := checked("""
	fn eat(move text String) Int {
		return text.length()
	}

	fn f() Int {
		s := "hello"
		return eat(s)
	}
""")
	flow := build(hir, hir.funcs[1], cloned_of(hir))
	expect_equal(state_at_exit(flow, local(hir, 1, "s")), ST_MOVED)?
}

test "an owner never moved stays live" {
	hir := checked("""
	fn f() Int {
		s := "hello"
		return s.length()
	}
""")
	flow := build(hir, hir.funcs[0], cloned_of(hir))
	expect_equal(state_at_exit(flow, local(hir, 0, "s")), ST_LIVE)?
}
