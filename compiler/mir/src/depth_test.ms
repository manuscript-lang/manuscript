import (
	expect_equal, expect_true from "@std/test/test.ms",

	insert_stack_checks from "./depth.ms",
	frame_bound from "./frame.ms",
	MIR_TY_ENUM_BASE,
	MIR_TY_INT,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MOP_CALL,
	MOP_ICONST,
	MOP_IFACE_CALL,
	MOP_LOCAL_LOAD,
	MOP_RET,
	MirEnum,
	MirFunc,
	MirModule,
	MirStruct,
	kill_inst,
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

// A tower of `levels` records: the bottom holds `width` ints and each higher one holds
// two of the one below.
fn tower(levels, width Int) MirModule {
	var structs = [MirStruct(name: "L0", field_types: [MIR_TY_INT].repeated(width))]

	for level in 1..levels {
		below := MIR_TY_STRUCT_BASE + ((level - 1).to_uint32() or 0)
		structs.append(MirStruct(name: f"L{level}", field_types: [below, below]))
	}

	return MirModule(
		funcs: [
			sized_frame(
				"top",
				MIR_TY_STRUCT_BASE + ((levels - 1).to_uint32() or 0),
			)
		],
		structs: structs,
	)
}

test "a frame bound counts a tower of records exactly however deep it is" {
	// The top holds 2^39 bottoms of 4 words; the function's one constant adds a word.
	mir := tower(40, 4)
	expect_equal(frame_bound(mir, mir.funcs[0]), 4 * 8 * 549755813888 + 8)?
}

test "a record value held in the frame counts its memory, not one word" {
	// `leaf` loads its record parameter: the parameter's slot (4 words) and the loaded
	// value's own memory (4 words) and the word that names it.
	mir := MirModule(
		funcs: [leaf(MIR_TY_STRUCT_BASE)],
		structs: [
			MirStruct(name: "Quad", field_types: [MIR_TY_INT].repeated(4))
		],
	)
	expect_equal(frame_bound(mir, mir.funcs[0]), 32 + 8 + 32)?
}

test "a boxed enum is one word wherever it is held" {
	var mir = MirModule(
		funcs: [sized_frame("holder", MIR_TY_STRUCT_BASE)],
		structs: [
			MirStruct(
				name: "Holder",
				field_types: [MIR_TY_ENUM_BASE, MIR_TY_ENUM_BASE],
			)
		],
		enums: [
			MirEnum(
				name: "Tree",
				boxed: true,
				case_flat_offsets: [0],
				flat_field_types: [MIR_TY_ENUM_BASE, MIR_TY_ENUM_BASE],
			)
		],
	)

	// Two words for the two pointers, one for the function's constant.
	expect_equal(frame_bound(mir, mir.funcs[0]), 24)?
}

test "a boxed optional is one word wherever it is held" {
	// `type Node { next Node? }`: the optional of the record itself is one pointer.
	var mir = MirModule(
		funcs: [sized_frame("node", MIR_TY_STRUCT_BASE)],
		structs: [
			MirStruct(
				name: "Node",
				field_types: [MIR_TY_NULLABLE_BASE + MIR_TY_STRUCT_BASE],
			)
		],
		boxed_opts: [MIR_TY_STRUCT_BASE],
	)

	// One word for the pointer, one for the function's constant.
	expect_equal(frame_bound(mir, mir.funcs[0]), 16)?
}

test "insert_stack_checks keeps owners_marked true after appending frame structs" {
	var fields = [MIR_TY_INT].repeated(3000)
	fields.append(MIR_TY_STRING)

	var mir = MirModule(
		funcs: [forwarding("wide", MIR_TY_STRUCT_BASE, 0)],
		structs: [MirStruct(name: "Wide", field_types: fields)],
		owns_structs: [true],
	)
	expect_true(insert_stack_checks(mir))?
	expect_true(mir.structs.length() > 1)?
	expect_equal(mir.owns_structs.length(), mir.structs.length())?
	expect_equal(mir.owns_enums.length(), mir.enums.length())?
	expect_true(mir.owns_structs[1])?
}

test "a grow shim shows what its function shows, not a lambda's counter" {
	var f = forwarding("__lam_6397", MIR_TY_INT, 0)
	f.display = "main.closure"

	var mir = MirModule(funcs: [f])
	expect_true(insert_stack_checks(mir))?
	expect_equal(mir.funcs[1].display, "main.closure.grow")?
}

test "a removed instruction keeps no callee index or interface method slot" {
	var f = forwarding("callee", MIR_TY_INT, 7)
	call := f.blocks[0].insts[1].to_int()
	kill_inst(f, call)
	expect_equal(f.ops[call], 0)?
	expect_equal(f.a[call], 0)?
	expect_equal(f.b[call], 0)?

	var g = mir_func_new("g", false, 1, [MIR_TY_INT], MIR_TY_INT)
	b := g.new_block()
	x := g.emit(b, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, span_none())
	ex := g.push_extra(3)
	_fn := g.push_extra(6522)
	_argc := g.push_extra(1)
	_arg := g.push_extra(x)
	r := g.emit(b, MOP_IFACE_CALL, MIR_TY_INT, x, ex, span_none())
	g.terminate(b, MOP_RET, r, 0, span_none())
	kill_inst(g, r.to_int())
	expect_equal(g.extra[ex.to_int() + 1], 0)?
}
