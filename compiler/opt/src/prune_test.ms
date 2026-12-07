import (
	expect_false, expect_true from "@std/test/test.ms",

	prune_dead_funcs from "./inline.ms",
	MIR_TY_FN_BASE,
	MIR_TY_INT,
	MIR_TY_SET_BASE,
	MIR_TY_STRUCT_BASE,
	MIR_TY_VOID,
	MOP_CALL,
	MOP_ICONST,
	MOP_RET,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new from "@mir/mir.ms",
	span_none from "@syntax/span.ms",
)

fn const_fn(move name String, exported Bool, val Int) MirFunc {
	var f = mir_func_new(name, exported, 0, [], MIR_TY_INT)
	b := f.new_block()
	c := f.add_int(val)
	v := f.emit(b, MOP_ICONST, MIR_TY_INT, c, 0, span_none())
	f.terminate(b, MOP_RET, v, 0, span_none())
	return f
}

fn call_fn(move name String, exported Bool, callee Int) MirFunc {
	var f = mir_func_new(name, exported, 0, [], MIR_TY_VOID)
	b := f.new_block()
	ex := f.push_extra(0)
	_c := f.emit(b, MOP_CALL, MIR_TY_INT, callee.to_uint32() or 0, ex, span_none())
	f.terminate(b, MOP_RET, 0, 0, span_none())
	return f
}

test "prune_dead_funcs drops unreachable imported m<mi>__ exports and unused __* helpers when main exists" {
	var mod = MirModule(
		funcs: [
			const_fn("entry_export", true, 1),
			const_fn("m1__used", true, 2),
			const_fn("m1__unused", true, 3),
			const_fn("m2__tail_target", true, 4),
			const_fn("__env_free", true, 5),
			call_fn("main", false, 1),
		]
	)
	mod.funcs[1].tail_callee = 3
	prune_dead_funcs(mod)
	expect_false(mod.funcs[0].blocks.is_empty())?
	expect_false(mod.funcs[1].blocks.is_empty())?
	expect_true(mod.funcs[2].blocks.is_empty())?
	expect_false(mod.funcs[3].blocks.is_empty())?
	expect_true(mod.funcs[4].blocks.is_empty())?
	expect_false(mod.funcs[5].blocks.is_empty())?
}

test "prune_dead_funcs keeps closure helpers and Set element hooks when reached by live types" {
	var main_fn = mir_func_new(
		"main",
		false,
		0,
		[MIR_TY_FN_BASE, MIR_TY_SET_BASE],
		MIR_TY_VOID,
	)
	b := main_fn.new_block()
	main_fn.terminate(b, MOP_RET, 0, 0, span_none())

	var mod = MirModule(
		funcs: [
			const_fn("__env_free", true, 1),
			const_fn("__fn_slot_drop", true, 2),
			const_fn("__desc_eq_100", false, 3),
			const_fn("__desc_eq_101", false, 4),
			main_fn,
		],
		structs: [
			MirStruct(name: "InSet", field_types: [], eq_hook_fn: 3),
			MirStruct(name: "Unused", field_types: [], eq_hook_fn: 4),
		],
		map_keys: [MIR_TY_STRUCT_BASE],
	)
	prune_dead_funcs(mod)
	expect_false(mod.funcs[0].blocks.is_empty())?
	expect_false(mod.funcs[1].blocks.is_empty())?
	expect_false(mod.funcs[2].blocks.is_empty())?
	expect_true(mod.funcs[3].blocks.is_empty())?
	expect_false(mod.funcs[4].blocks.is_empty())?
}

test "prune_dead_funcs keeps imported exports when no main exists" {
	var mod = MirModule(
		funcs: [
			const_fn("m1__lib_export", true, 1),
			const_fn("dead_private", false, 2),
		]
	)
	prune_dead_funcs(mod)
	expect_false(mod.funcs[0].blocks.is_empty())?
	expect_true(mod.funcs[1].blocks.is_empty())?
}
