import (
	expect_equal, expect_true from "@std/test/test.ms",

	build_cgu_plan,
	cgu_shape_sym,
	cgu_type_desc_sym,
	cgu_type_key,
	cgu_vtable_sym,
	should_split_module from "./cgu.ms",
	MIR_TY_BOOL,
	MIR_TY_INT,
	MIR_TY_MAP_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_SET_BASE,
	MIR_TY_STRUCT_BASE,
	MOP_CALL,
	MOP_ICONST,
	MOP_RET,
	MirFunc,
	MirModule,
	MirStruct,
	mir_func_new from "./mir.ms",
	Span from "@syntax/span.ms",
)

fn const_fn(move name String, file UInt32, val Int) MirFunc {
	var f = mir_func_new(name, true, 0, [], MIR_TY_INT)
	f.span = Span(file, 1, 10)

	b := f.new_block()
	ci := f.add_int(val)
	v := f.emit(b, MOP_ICONST, MIR_TY_INT, ci, 0, Span(file, 1, 5))
	f.terminate(b, MOP_RET, v, 0, Span(file, 5, 10))
	return f
}

test "canonical symbols are stable when module order changes" {
	// Module A (file 0) and Module B (file 1) vs swapped order (B at 0, A at 1).
	fa1 := const_fn("m0__alpha", 0, 10)
	fb1 := const_fn("m1__beta", 1, 20)
	var mod1 = MirModule(
		funcs: [fa1, fb1],
		structs: [
			MirStruct(name: "m0__Item", field_types: [MIR_TY_INT]),
			MirStruct(name: "m1__Box", field_types: [MIR_TY_INT]),
		],
		source_files: ["pkg/a.ms", "pkg/b.ms"],
	)
	fb2 := const_fn("m0__beta", 0, 20)
	fa2 := const_fn("m1__alpha", 1, 10)
	var mod2 = MirModule(
		funcs: [fb2, fa2],
		structs: [
			MirStruct(name: "m0__Box", field_types: [MIR_TY_INT]),
			MirStruct(name: "m1__Item", field_types: [MIR_TY_INT]),
		],
		source_files: ["pkg/b.ms", "pkg/a.ms"],
	)
	p1 := build_cgu_plan(mod1, true)
	p2 := build_cgu_plan(mod2, true)
	expect_equal(p1.fn_symbols[0], p2.fn_symbols[1])?
	expect_equal(p1.fn_symbols[1], p2.fn_symbols[0])?
	expect_equal(p1.struct_ir_names[0], p2.struct_ir_names[1])?
	expect_equal(p1.struct_ir_names[1], p2.struct_ir_names[0])?
	expect_equal(
		cgu_type_desc_sym(mod1, p1, MIR_TY_STRUCT_BASE),
		cgu_type_desc_sym(mod2, p2, MIR_TY_STRUCT_BASE + 1),
	)?
	expect_equal(p1.cgus.length(), 3)?
	expect_equal(p1.cgus[0].name, "__ms_common")?
	expect_equal(p1.cgus[1].name, "pkg/a.ms")?
	expect_equal(p1.cgus[2].name, "pkg/b.ms")?
	expect_equal(p1.cgus[1].cgu_id, p2.cgus[1].cgu_id)?
}

test "a test function's symbol does not depend on how many functions precede it" {
	// Adding a function in an earlier file renumbers every `__ms_test_<N>` after it.
	var t1 = const_fn("__ms_test_7", 0, 1)
	t1.display = "test adds"

	var t2 = const_fn("__ms_test_9", 0, 1)
	t2.display = "test adds"

	p1 := build_cgu_plan(MirModule(funcs: [t1.clone()], source_files: ["a.ms"]), true)
	p2 := build_cgu_plan(MirModule(funcs: [t2], source_files: ["a.ms"]), true)
	expect_equal(p1.fn_symbols[0], p2.fn_symbols[0])?

	// Two tests of one file stay distinct through their display names.
	var t3 = const_fn("__ms_test_8", 0, 2)
	t3.display = "test subtracts"

	p3 := build_cgu_plan(MirModule(funcs: [t1, t3], source_files: ["a.ms"]), true)
	expect_true(p3.fn_symbols[0] != p3.fn_symbols[1])?
}

test "pass-2 collision disambiguation distinguishes same-stem lambdas" {
	var l1 = const_fn("__lam_1", 0, 111)
	l1.display = "main.closure"

	var l2 = const_fn("__lam_2", 0, 222)
	l2.display = "main.closure"

	var m = MirModule(funcs: [l1, l2], source_files: ["a.ms", "b.ms"])
	p := build_cgu_plan(m, true)
	expect_true(p.fn_symbols[0] != p.fn_symbols[1])?
	expect_true(should_split_module(m, false, true) == false)?

	// Adding a function in file 1 enables forced split.
	fb := const_fn("m1__other", 1, 7)
	var caller = mir_func_new("m0__call_other", true, 0, [], MIR_TY_INT)
	caller.span = Span(0, 1, 10)

	blk := caller.new_block()
	ex := caller.push_extra(0)
	res := caller.emit(blk, MOP_CALL, MIR_TY_INT, 2, ex, Span(0, 1, 5))
	caller.terminate(blk, MOP_RET, res, 0, Span(0, 5, 10))
	m.funcs.append(fb)
	m.funcs.append(caller)
	expect_true(should_split_module(m, true, true))?

	p2 := build_cgu_plan(m, true)
	expect_equal(p2.cgus[1].name, "a.ms")?
	expect_true(p2.cgus[1].ref_funcs.contains(2))?
}

test "duplicate source_files spellings merge into one CGU with unique table symbols" {
	f0 := const_fn("m0__one", 0, 1)
	f1 := const_fn("m1__two", 1, 2)
	f2 := const_fn("m2__three", 2, 3)
	m := MirModule(
		funcs: [f0, f1, f2],
		source_files: [
			"@std/core/core.ms", "/repo/src/stdlib/core/core.ms", "src/main.ms"
		],
	)
	p := build_cgu_plan(m, true)
	expect_equal(p.cgus.length(), 3)?
	expect_equal(p.cgus[0].name, "__ms_common")?
	expect_equal(p.cgus[1].name, "@std/core.ms")?
	expect_equal(p.cgus[1].func_indices.length(), 2)?
	expect_equal(p.cgus[2].name, "src/main.ms")?
	expect_true(p.cgus[1].table_symbol != p.cgus[2].table_symbol)?
}

test "Set[T] and Map[T, Bool] keep distinct keys/shapes/vtables while sharing MsTypeDesc" {
	f0 := const_fn("m0__a", 0, 1)
	f1 := const_fn("m1__b", 1, 2)
	m := MirModule(
		funcs: [f0, f1],
		structs: [MirStruct(name: "m0__Show", field_types: [], is_iface: true)],
		map_keys: [MIR_TY_INT],
		map_vals: [MIR_TY_BOOL],
		source_files: ["a.ms", "b.ms"],
	)
	p := build_cgu_plan(m, true)
	map_ty := MIR_TY_MAP_BASE
	set_ty := MIR_TY_SET_BASE
	expect_true(cgu_type_key(m, p, map_ty) != cgu_type_key(m, p, set_ty))?
	expect_true(cgu_shape_sym(m, p, map_ty) != cgu_shape_sym(m, p, set_ty))?
	expect_true(cgu_vtable_sym(m, p, map_ty, 0) != cgu_vtable_sym(m, p, set_ty, 0))?
	expect_equal(cgu_type_desc_sym(m, p, map_ty), cgu_type_desc_sym(m, p, set_ty))?
}

test "Promise[T] collects module.error_struct_ty into worker CGU used_structs" {
	var fp = mir_func_new("m0__async_work", true, 1, [MIR_TY_PROMISE_BASE], MIR_TY_INT)
	fp.span = Span(0, 1, 10)

	b := fp.new_block()
	ci := fp.add_int(0)
	v := fp.emit(b, MOP_ICONST, MIR_TY_INT, ci, 0, Span(0, 1, 5))
	fp.terminate(b, MOP_RET, v, 0, Span(0, 5, 10))

	fb := const_fn("m1__other", 1, 2)
	m := MirModule(
		funcs: [fp, fb],
		structs: [MirStruct(name: "Error", field_types: [MIR_TY_INT])],
		promise_inners: [MIR_TY_INT],
		error_struct_ty: MIR_TY_STRUCT_BASE,
		source_files: ["a.ms", "b.ms"],
	)
	p := build_cgu_plan(m, true)
	expect_true(p.cgus[1].used_structs.contains(0))?
}
