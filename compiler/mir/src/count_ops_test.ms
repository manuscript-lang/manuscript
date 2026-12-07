import (
	expect_equal, expect_true from "@std/test/test.ms",

	count_ops from "./count_ops.ms",
	MIR_TY_INT, MOP_CALL, MOP_ICONST, MOP_RET, MirModule, mir_func_new from "./mir.ms",
	verify_mir from "./verify.ms",
	span_none from "@syntax/span.ms",
)

// One function of two blocks: an entry of two instructions that jumps on, and an exit
// of one instruction.
fn two_blocks() MirModule {
	var f = mir_func_new("main", true, 0, [], MIR_TY_INT)
	entry := f.new_block()
	exit := f.new_block()
	one := f.add_int(1)
	first := f.emit(entry, MOP_ICONST, MIR_TY_INT, one, 0, span_none())
	_second := f.emit(entry, MOP_ICONST, MIR_TY_INT, one, 0, span_none())
	f.terminate(entry, MOP_RET, first, 0, span_none())

	last := f.emit(exit, MOP_ICONST, MIR_TY_INT, one, 0, span_none())
	f.terminate(exit, MOP_RET, last, 0, span_none())
	return MirModule(funcs: [f])
}

test "count_ops adds msrt_ops_add at the head of every block, sized by its instructions" {
	var mod = two_blocks()
	count_ops(mod)
	expect_equal(mod.funcs.length(), 2)?
	expect_equal(mod.funcs[1].name, "msrt_ops_add")?
	expect_true(mod.funcs[1].is_extern)?
	expect_equal(verify_mir(mod).length(), 0)?

	f := mod.funcs[0]
	expect_equal(f.blocks[0].insts.length(), 4)?
	expect_equal(f.blocks[1].insts.length(), 3)?

	// Each block counts its instructions and its terminator: 2 + 1 and 1 + 1.
	sizes := [3, 2]

	for at in 0..2 {
		block := f.blocks[at]
		expect_true(f.ops[block.insts[0].to_int()] == MOP_ICONST)?
		expect_equal(f.ints[f.a[block.insts[0].to_int()].to_int()], sizes[at])?
		expect_true(f.ops[block.insts[1].to_int()] == MOP_CALL)?
		expect_equal(f.a[block.insts[1].to_int()], 1)?
	}
}
