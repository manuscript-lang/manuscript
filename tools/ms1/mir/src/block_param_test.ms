import (
	expect_equal, expect_true from "@std/test/test.ms",

	MIR_NONE, MIR_TY_STRING, MOP_DROP, edge_args_of from "./mir.ms",
	sum_loop_module from "./mir_fixtures.ms",
	print_mir from "./print.ms",
	verify_mir from "./verify.ms",
	span_none from "@syntax/span.ms",
)

test "a loop with block parameters verifies and prints its edge arguments" {
	m := sum_loop_module()
	expect_equal(verify_mir(m).length(), 0)?

	text := print_mir(m)
	expect_true(text.contains("= param 0: Int"))?
	expect_true(text.contains("jmp bb1(v"))?
}

test "the verifier rejects an edge that passes the wrong number of values" {
	var m = sum_loop_module()
	entry_term := m.funcs[0].blocks[0].term
	m.funcs[0].set_edge_args(entry_term, 0, [])

	errors := verify_mir(m)
	expect_equal(errors.length(), 1)?
	expect_true(errors[0].contains("passes 0 values to 2 parameters"))?
}

test "the verifier rejects a value used where its definition does not dominate" {
	var m = sum_loop_module()

	// bb3 uses the loop's total; pass it from bb2's constant instead, which does not
	// dominate bb1.
	one := m.funcs[0].blocks[2].insts[0]
	m.funcs[0].set_edge_args(m.funcs[0].blocks[0].term, 0, [one, one])

	errors := verify_mir(m)
	expect_true(errors.length() >= 1)?
	expect_true(errors[0].contains("does not dominate"))?
}

test "edge arguments follow the terminator through a copy of the function" {
	m := sum_loop_module()
	c := m.funcs[0].clone()
	back := c.blocks[2].term
	expect_equal(edge_args_of(c, back, 0).length(), 2)?
}

test "the verifier rejects a drop of a local ownership says is only a view" {
	var m = sum_loop_module()
	view := m.funcs[0].add_local(MIR_TY_STRING)
	m.funcs[0].owner_locals = (0..m.funcs[0].local_types.length().to_int_wrapping()).map(
		i => i != view.to_int()
	)
	void m.funcs[0].emit(0, MOP_DROP, MIR_TY_STRING, view, MIR_NONE, span_none())

	errors := verify_mir(m)
	expect_true(errors.any(e => e.contains("owns nothing")))?
}
