import (
	expect_equal, expect_true from "@std/test/test.ms",

	insert_stack_checks from "./depth.ms",
	MIR_TY_INT,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MOP_CALL,
	MOP_ICONST,
	MOP_LOCAL_LOAD,
	MOP_RET,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new from "./mir.ms",
	print_mir from "./print.ms",
	verify_mir from "./verify.ms",
	span_none from "@syntax/span.ms",
)

// `fn <name>(x <ty>) <ty> => <callee>(x)`: one call, then return its result.
fn forwarding(name String, ty, callee UInt32) MirFunc {
	var f = mir_func_new(name.clone(), false, 1, [ty], ty)
	b := f.new_block()
	x := f.emit(b, MOP_LOCAL_LOAD, ty, 0, 0, span_none())
	ex := f.push_extra(1)
	_a := f.push_extra(x)
	r := f.emit(b, MOP_CALL, ty, callee, ex, span_none())
	f.terminate(b, MOP_RET, r, 0, span_none())
	return f
}

// A function with one local of type `ty`: its frame holds that type.
fn sized_frame(name String, ty UInt32) MirFunc {
	var f = mir_func_new(name.clone(), false, 0, [ty], MIR_TY_INT)
	b := f.new_block()
	zero := f.add_int(0)
	n := f.emit(b, MOP_ICONST, MIR_TY_INT, zero, 0, span_none())
	f.terminate(b, MOP_RET, n, 0, span_none())
	return f
}

fn leaf(ty UInt32) MirFunc {
	var f = mir_func_new("leaf", false, 1, [ty], ty)
	b := f.new_block()
	x := f.emit(b, MOP_LOCAL_LOAD, ty, 0, 0, span_none())
	f.terminate(b, MOP_RET, x, 0, span_none())
	return f
}

test "a function that calls itself gets the check and a grow shim" {
	var mir = MirModule(funcs: [forwarding("down", MIR_TY_INT, 0)])
	expect_true(insert_stack_checks(mir))?
	expect_equal(mir.funcs.length(), 2)?
	expect_equal(verify_mir(mir).length(), 0)?
	expect_equal(mir.structs.length(), 1)?

	text := print_mir(mir)
	expect_true(text.contains("stack.low"))?
	expect_true(text.contains("task.grow"))?
	expect_true(text.contains("fn @down.grow"))?
	expect_equal(text.split("stack.low").length(), 2)?
}

test "a call cycle is checked in every member, and equal signatures share one frame record" {
	var mir = MirModule(
		funcs: [
			forwarding("even", MIR_TY_INT, 1),
			forwarding("odd", MIR_TY_INT, 0),
			forwarding("name", MIR_TY_STRING, 2),
		]
	)
	expect_true(insert_stack_checks(mir))?
	expect_equal(verify_mir(mir).length(), 0)?
	expect_equal(print_mir(mir).split("stack.low").length(), 4)?
	expect_equal(mir.structs.length(), 2)?
}

test "a function outside any cycle is left alone" {
	var mir = MirModule(funcs: [leaf(MIR_TY_INT), forwarding("once", MIR_TY_INT, 0)])
	expect_equal(insert_stack_checks(mir), false)?
	expect_equal(mir.funcs.length(), 2)?
	expect_equal(mir.structs.length(), 0)?
}

test "a function with a large frame is checked, and a very large one splits into a check and a body" {
	var mir = MirModule(
		funcs: [
			sized_frame("mid", MIR_TY_STRUCT_BASE),
			sized_frame("huge", MIR_TY_STRUCT_BASE + 1),
		],
		structs: [
			MirStruct(
				name: "Mid",
				field_types: [MIR_TY_INT].repeated(1500),
			),
			MirStruct(
				name: "Wide",
				field_types: [MIR_TY_INT].repeated(3000),
			),
		],
	)
	expect_true(insert_stack_checks(mir))?
	expect_equal(verify_mir(mir).length(), 0)?

	text := print_mir(mir)
	expect_true(text.contains("fn @huge.body"))?
	expect_equal(text.contains("fn @mid.body"), false)?
	expect_equal(text.split("stack.low").length(), 3)?
}
