import (
	expect_true from "@std/test/test.ms",

	emit_llvm_cgus, emit_llvm_ir from "./emit_llvm.ms",
	build_cgu_plan from "@mir/cgu.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_FN_BASE,
	MIR_TY_INT,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT64,
	MIR_TY_VOID,
	MOP_ADD_CHK,
	MOP_BIT_POPCNT,
	MOP_BIT_ROTL,
	MOP_BIT_SHL,
	MOP_BIT_XOR,
	MOP_BLOCK_PARAM,
	MOP_BRIF,
	MOP_CALL,
	MOP_CLOSURE,
	MOP_DROP,
	MOP_FCONST,
	MOP_FIELD_GET,
	MOP_ICONST,
	MOP_IFACE_BOX,
	MOP_IFACE_IS,
	MOP_JMP,
	MOP_LIST_CONST_VIEW,
	MOP_LIST_GET,
	MOP_LIST_NEW_CAP,
	MOP_LIST_SORT,
	MOP_LIST_SORT_CMP,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_CONTAINS,
	MOP_MAP_ELEM_ADDR,
	MOP_MAP_NEW,
	MOP_MAP_UPDATE,
	MOP_PRINT_INT,
	MOP_PRINT_STR,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_LINE_AT,
	MOP_STR_SCALAR_AT,
	MOP_STR_SPLIT,
	MOP_STR_SPLIT_FRAME,
	MOP_UNWINDING,
	MOP_WRAP_MUL,
	MirEnum,
	MirModule,
	MirScope,
	MirStruct,
	mir_func_new from "@mir/mir.ms",
	sum_loop_module from "@mir/mir_fixtures.ms",
	described_natives from "@natives/described.ms",
	Span, span_none from "@syntax/span.ms",
)

test "emits valid LLVM IR with checked arithmetic and C main wrapper" {
	var f = mir_func_new("main", false, 0, [], MIR_TY_INT)
	bb := f.new_block()
	c1 := f.add_int(20)
	c2 := f.add_int(22)
	v1 := f.emit(bb, MOP_ICONST, MIR_TY_INT, c1, 0, span_none())
	v2 := f.emit(bb, MOP_ICONST, MIR_TY_INT, c2, 0, span_none())
	sum := f.emit(bb, MOP_ADD_CHK, MIR_TY_INT, v1, v2, span_none())
	f.terminate(bb, MOP_RET, sum, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f], uses_runtime: false))
	expect_true(ir.contains("define i64 @ms_fn_main"))?
	expect_true(ir.contains("@llvm.sadd.with.overflow.i64"))?
	expect_true(ir.contains("define i32 @main"))?
}

test "emits MsString, print calls, and msrt_start when uses_runtime is true" {
	var f = mir_func_new("main", false, 0, [], MIR_TY_VOID)
	bb := f.new_block()
	s0 := f.add_string("hi")
	sv := f.emit(bb, MOP_SCONST, MIR_TY_STRING, s0, 0, span_none())
	_p1 := f.emit(bb, MOP_PRINT_STR, MIR_TY_VOID, sv, 0, span_none())
	c0 := f.add_int(42)
	iv := f.emit(bb, MOP_ICONST, MIR_TY_INT, c0, 0, span_none())
	_p2 := f.emit(bb, MOP_PRINT_INT, MIR_TY_VOID, iv, 0, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f], uses_runtime: true))
	expect_true(ir.contains("%MsString = type { ptr, i64 }"))?
	expect_true(ir.contains("@msrt_io_write_stdout_end"))?
	expect_true(ir.contains("@msrt_int_to_string"))?
	expect_true(ir.contains("@msrt_start"))?
}

test "emits nominal struct layout, field access, and method calls" {
	var f = mir_func_new("main", false, 0, [100], MIR_TY_INT)
	bb := f.new_block()
	c1 := f.add_int(10)
	c2 := f.add_int(32)
	v1 := f.emit(bb, MOP_ICONST, MIR_TY_INT, c1, 0, span_none())
	v2 := f.emit(bb, MOP_ICONST, MIR_TY_INT, c2, 0, span_none())
	ex := f.push_extra(2)
	_a := f.push_extra(v1)
	_b := f.push_extra(v2)
	st := f.emit(bb, MOP_STRUCT_INIT, 100, 0, ex, span_none())
	x := f.emit(bb, MOP_FIELD_GET, MIR_TY_INT, st, 0, span_none())
	f.terminate(bb, MOP_RET, x, 0, span_none())

	m := MirModule(
		funcs: [f],
		structs: [
			MirStruct(name: "Point", field_types: [MIR_TY_INT, MIR_TY_INT])
		],
		uses_runtime: false,
	)
	ir := emit_llvm_ir(m)
	expect_true(ir.contains("%struct.Point = type { i64, i64 }"))?
	expect_true(ir.contains("insertvalue %struct.Point"))?
	expect_true(ir.contains("extractvalue %struct.Point"))?
}

test "emits ptr %l0 for var params and passes ptr on call" {
	var f = mir_func_new("bump", false, 1, [MIR_TY_INT], MIR_TY_VOID)
	f.param_is_var = [true]

	bb := f.new_block()
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f], uses_runtime: false))
	expect_true(ir.contains("define void @ms_fn_bump(ptr %l0)"))?
}

test "emits i32/zext casts and { i1, T } nullable aggregate IR" {
	opt_int := MIR_TY_NULLABLE_BASE + MIR_TY_INT
	var f = mir_func_new("opt_u32", false, 1, [10], opt_int)
	bb := f.new_block()
	v0 := f.emit(bb, 3, 10, 0, 0, span_none())
	v1 := f.emit(bb, 28, MIR_TY_INT, v0, 0, span_none())
	v2 := f.emit(bb, 30, opt_int, v1, 0, span_none())
	f.terminate(bb, MOP_RET, v2, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f], uses_runtime: false))
	expect_true(ir.contains("define { i1, i64 } @ms_fn_opt_u32(i32 %p0)"))?
	expect_true(ir.contains("zext i32 %v1 to i64"))?
	expect_true(ir.contains("insertvalue { i1, i64 }"))?
}

test "emits %enum.<name> and { i1, T, E } Result IR" {
	var f = mir_func_new("make_ok", false, 1, [MIR_TY_INT], MIR_TY_RESULT_BASE)
	bb := f.new_block()
	v0 := f.emit(bb, 3, MIR_TY_INT, 0, 0, span_none())
	v1 := f.emit(bb, 36, MIR_TY_RESULT_BASE, v0, 0, span_none())
	f.terminate(bb, MOP_RET, v1, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			uses_runtime: false,
			result_oks: [MIR_TY_INT],
			result_errs: [MIR_TY_STRING],
		)
	)
	expect_true(ir.contains("define { i1, i64, %MsString } @ms_fn_make_ok"))?
	expect_true(ir.contains("insertvalue { i1, i64, %MsString }"))?
}

test "emits %MsList and ms_list_extend_grow for List[Int] append" {
	var f = mir_func_new("push_one", false, 0, [15000], MIR_TY_VOID)
	bb := f.new_block()
	c0 := f.add_int(42)
	v0 := f.emit(bb, MOP_ICONST, MIR_TY_INT, c0, 0, span_none())
	p0 := f.emit(bb, 25, 15000, 0, 0, span_none())
	_a := f.emit(bb, 55, MIR_TY_VOID, p0, v0, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(funcs: [f], uses_runtime: true, list_elems: [MIR_TY_INT])
	)
	expect_true(ir.contains("%MsList = type { ptr, i64, i64 }"))?
	expect_true(ir.contains("@ms_list_extend_grow"))?
	expect_true(ir.contains("call ptr @ms_list_extend_grow(ptr %gh"))?
}

test "emits %MsMap, %MsTypeDesc, and msrt_map_add for Map[String, UInt32]" {
	var f = mir_func_new("init_map", false, 0, [17500], MIR_TY_INT)
	bb := f.new_block()
	v0 := f.emit(bb, 65, 17500, 0, 0, span_none())
	v1 := f.emit(bb, 69, MIR_TY_INT, v0, 0, span_none())
	f.terminate(bb, MOP_RET, v1, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(funcs: [f], uses_runtime: true, map_keys: [4], map_vals: [10])
	)
	expect_true(ir.contains("%MsMap = type"))?
	expect_true(ir.contains("%MsTypeDesc = type"))?
	expect_true(ir.contains("@.desc_map.0"))?
	expect_true(ir.contains("@msrt_map_add"))?
}

test "looks up Int and String keyed maps with an inline probe, other keys through the runtime" {
	var f = mir_func_new("look", false, 0, [], MIR_TY_BOOL)
	bb := f.new_block()
	m := f.emit(bb, MOP_MAP_NEW, MIR_TY_MAP_BASE, 0, 0, span_none())
	k := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(7), 0, span_none())
	has := f.emit(bb, MOP_MAP_CONTAINS, MIR_TY_BOOL, m, k, span_none())
	f.terminate(bb, MOP_RET, has, 0, span_none())

	ints := emit_llvm_ir(
		MirModule(
			funcs: [f.clone()],
			uses_runtime: true,
			map_keys: [MIR_TY_INT],
			map_vals: [MIR_TY_INT],
		)
	)
	expect_true(
		ints.contains(
			"define internal ptr @.probe_int.24.16(ptr %m, ptr %key) alwaysinline"
		)
	)?
	expect_true(ints.contains("call ptr @.probe_int.24.16"))?
	expect_true(ints.contains("%k = load i64, ptr %key"))?
	expect_true(not ints.contains("call i8 @msrt_map_contains"))?

	strs := emit_llvm_ir(
		MirModule(
			funcs: [f.clone()],
			uses_runtime: true,
			map_keys: [MIR_TY_STRING],
			map_vals: [MIR_TY_INT],
		)
	)
	expect_true(
		strs.contains(
			"define internal ptr @.probe_str.32.24(ptr %m, ptr %key) alwaysinline"
		)
	)?
	expect_true(not strs.contains("call i8 @msrt_map_contains"))?

	floats := emit_llvm_ir(
		MirModule(
			funcs: [f],
			uses_runtime: true,
			map_keys: [MIR_TY_FLOAT64],
			map_vals: [MIR_TY_INT],
		)
	)
	expect_true(not floats.contains(".probe_"))?
	expect_true(floats.contains("call i8 @msrt_map_contains"))?
}

test "emits a generic native with the value's address and its type descriptor" {
	var put = mir_func_new(
		"msrt_promise_put__M1",
		false,
		3,
		[MIR_TY_INT, MIR_TY_INT, MIR_TY_INT],
		MIR_TY_VOID,
	)
	put.is_extern = true

	var f = mir_func_new("main", false, 0, [], MIR_TY_VOID)
	bb := f.new_block()
	a := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(7), 0, span_none())
	b := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(8), 0, span_none())
	c := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	ex := f.push_extra(3)
	_x0 := f.push_extra(a)
	_x1 := f.push_extra(b)
	_x2 := f.push_extra(c)
	_call := f.emit(bb, MOP_CALL, MIR_TY_VOID, 1, ex, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f, put],
			uses_runtime: true,
			described_natives: described_natives(),
		)
	)
	expect_true(ir.contains("declare void @msrt_promise_put(i64, ptr, ptr, i64)"))?
	expect_true(ir.contains("call void @msrt_promise_put(i64 %v"))?
	expect_true(ir.contains("ptr @msrt_desc_int, i64 %v"))?
}

test "formats stdlib paths as @std/... in LLVM fault metadata" {
	var f = mir_func_new("shift_left", false, 0, [], MIR_TY_VOID)
	bb := f.new_block()
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			uses_runtime: true,
			source_files: ["/repo/src/stdlib/math/math.ms"],
			source_line_starts: [[0]],
		)
	)
	expect_true(ir.contains("@std/math/math.ms"))?
}

test "sorts sized-int and float lists via msrt_list_sort_in_place with typed comparators" {
	u_lty := MIR_TY_LIST_BASE
	f_lty := MIR_TY_LIST_BASE + 1
	var f = mir_func_new("sort_demo", false, 0, [u_lty, f_lty], MIR_TY_VOID)
	bb := f.new_block()
	up := f.emit(bb, MOP_LOCAL_ADDR, u_lty, 0, 0, span_none())
	_s0 := f.emit(bb, MOP_LIST_SORT, MIR_TY_VOID, up, 0, span_none())
	fp := f.emit(bb, MOP_LOCAL_ADDR, f_lty, 1, 0, span_none())
	_s1 := f.emit(bb, MOP_LIST_SORT, MIR_TY_VOID, fp, 0, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			list_elems: [MIR_TY_UINT64, MIR_TY_FLOAT64],
			uses_runtime: true,
		)
	)
	expect_true(ir.contains("call void @msrt_list_sort_in_place(ptr %v"))?
	expect_true(ir.contains("ptr @.ms_cmp_u64, ptr null)"))?
	expect_true(ir.contains("ptr @.ms_cmp_f64, ptr null)"))?
	expect_true(ir.contains("define internal i64 @.ms_cmp_u64"))?
	expect_true(ir.contains("define internal i64 @.ms_cmp_f64"))?
}

test "emits MOP_DROP calls and MsTypeDesc drop glue for strings, collections, is_word objects, and structs" {
	word_ty := MIR_TY_STRUCT_BASE
	rec_ty := MIR_TY_STRUCT_BASE + 1
	list_ty := MIR_TY_LIST_BASE
	map_ty := MIR_TY_MAP_BASE
	var f = mir_func_new(
		"drop_demo",
		false,
		0,
		[MIR_TY_STRING, list_ty, map_ty, word_ty, rec_ty, MIR_TY_BOOL],
		MIR_TY_VOID,
	)
	bb := f.new_block()
	_d0 := f.emit(bb, MOP_DROP, MIR_TY_STRING, 0, MIR_NONE, span_none())
	_d1 := f.emit(bb, MOP_DROP, list_ty, 1, 5, span_none())
	_d2 := f.emit(bb, MOP_DROP, map_ty, 2, MIR_NONE, span_none())
	_d3 := f.emit(bb, MOP_DROP, word_ty, 3, MIR_NONE, span_none())
	_d4 := f.emit(bb, MOP_DROP, rec_ty, 4, MIR_NONE, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			structs: [
				MirStruct(
					name: "BigInt",
					field_types: [MIR_TY_INT],
					is_word: true,
				),
				MirStruct(
					name: "Holder",
					field_types: [MIR_TY_STRING, MIR_TY_INT],
				),
			],
			list_elems: [rec_ty],
			map_keys: [MIR_TY_STRING],
			map_vals: [word_ty],
			uses_runtime: true,
		)
	)
	expect_true(ir.contains("call void @msrt_string_free(ptr %l0)"))?
	expect_true(ir.contains("call void @msrt_list_drop(ptr %l1, ptr @.desc_struct.1)"))?
	expect_true(
		ir.contains(
			"call void @msrt_map_drop(ptr %l2, ptr @msrt_desc_string, ptr @.desc_struct.0)"
		)
	)?
	expect_true(ir.contains("call void @msrt_obj_drop(ptr %dw_d"))?
	expect_true(ir.contains("call void @.drop_struct.1(ptr %l4)"))?
	expect_true(ir.contains("define internal void @.drop_struct.1(ptr %slot)"))?
	expect_true(
		ir.contains(
			"@.desc_struct.0 = private unnamed_addr constant %MsTypeDesc { i32 8, i32 8, i32 5,"
		)
	)?
	expect_true(ir.contains("ptr @.drop_struct.1, ptr @.copy_struct.1"))?
}

test "scalar runtime operations are one instruction or intrinsic each" {
	var f = mir_func_new("bits_demo", false, 2, [MIR_TY_INT, MIR_TY_INT], MIR_TY_INT)
	bb := f.new_block()
	x := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, span_none())
	y := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	_a := f.emit(bb, MOP_BIT_XOR, MIR_TY_INT, x, y, span_none())
	_b := f.emit(bb, MOP_BIT_SHL, MIR_TY_INT, x, y, span_none())
	_c := f.emit(bb, MOP_BIT_ROTL, MIR_TY_INT, x, y, span_none())
	_d := f.emit(bb, MOP_BIT_POPCNT, MIR_TY_INT, x, 0, span_none())
	r := f.emit(bb, MOP_WRAP_MUL, MIR_TY_INT, x, y, span_none())
	f.terminate(bb, MOP_RET, r, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f]))
	expect_true(ir.contains("xor i64 %v"))?
	expect_true(ir.contains(", 63\n"))?
	expect_true(ir.contains("shl i64 %v"))?
	expect_true(ir.contains("call i64 @llvm.fshl.i64(i64 %v"))?
	expect_true(ir.contains("call i64 @llvm.ctpop.i64(i64 %v"))?
	expect_true(ir.contains("= mul i64 %v"))?
}

test "an indexed Int list literal is constant data, not a built list" {
	lty := MIR_TY_LIST_BASE
	var f = mir_func_new("table_demo", false, 0, [], MIR_TY_INT)
	bb := f.new_block()
	id := f.add_list_const([5, -3, 7])
	view := f.emit(bb, MOP_LIST_CONST_VIEW, lty, id, 0, span_none())
	i0 := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, span_none())
	got := f.emit(bb, MOP_LIST_GET, MIR_TY_INT, view, i0, span_none())
	f.terminate(bb, MOP_RET, got, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(funcs: [f], list_elems: [MIR_TY_INT], uses_runtime: true)
	)
	expect_true(
		ir.contains(
			"@.lc.0.0 = private unnamed_addr constant [3 x i64] [i64 5, i64 -3, i64 7]"
		)
	)?
	expect_true(ir.contains("insertvalue %MsList undef, ptr @.lc.0.0, 0"))?
	expect_true(not ir.contains("msrt_list_append"))?
}

test "a read-only split keeps its pieces in the frame" {
	var f = mir_func_new(
		"split_demo",
		false,
		2,
		[MIR_TY_STRING, MIR_TY_STRING],
		MIR_TY_INT,
	)
	bb := f.new_block()
	t := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 0, 0, span_none())
	sep := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 1, 0, span_none())
	lty := MIR_TY_LIST_BASE
	_l := f.emit(bb, MOP_STR_SPLIT_FRAME, lty, t, sep, span_none())
	z := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	f.terminate(bb, MOP_RET, z, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(funcs: [f], list_elems: [MIR_TY_STRING], uses_runtime: true)
	)
	expect_true(ir.contains("alloca [8 x %MsString]"))?
	expect_true(ir.contains("call void @msrt_string_split_view_into("))?
	expect_true(not ir.contains("call void @msrt_string_split("))?
}

test "split emits owning msrt_string_split" {
	var f = mir_func_new(
		"split_owned_demo",
		false,
		2,
		[MIR_TY_STRING, MIR_TY_STRING],
		MIR_TY_INT,
	)
	bb := f.new_block()
	t := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 0, 0, span_none())
	sep := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 1, 0, span_none())
	lty := MIR_TY_LIST_BASE
	_l := f.emit(bb, MOP_STR_SPLIT, lty, t, sep, span_none())
	z := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	f.terminate(bb, MOP_RET, z, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(funcs: [f], list_elems: [MIR_TY_STRING], uses_runtime: true)
	)
	expect_true(ir.contains("call void @msrt_string_split("))?
	expect_true(not ir.contains("call void @msrt_string_split_view("))?
}

test "scalar_at reads an ASCII byte in line" {
	var f = mir_func_new(
		"scalar_demo",
		false,
		2,
		[MIR_TY_STRING, MIR_TY_INT],
		MIR_TY_INT,
	)
	bb := f.new_block()
	t := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 0, 0, span_none())
	off := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	def := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	ex := f.push_extra(off)
	_d := f.push_extra(def)
	_h := f.push_extra(def)
	r := f.emit(bb, MOP_STR_SCALAR_AT, MIR_TY_INT, t, ex, span_none())
	f.terminate(bb, MOP_RET, r, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f], uses_runtime: true))
	expect_true(ir.contains("sa_probe"))?
	expect_true(ir.contains("call i64 @msrt_string_scalar_at("))?
}

test "a list that reserves room is built with its capacity" {
	var f = mir_func_new("reserve_demo", false, 1, [MIR_TY_INT], MIR_TY_INT)
	bb := f.new_block()
	n := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, span_none())
	_l := f.emit(bb, MOP_LIST_NEW_CAP, MIR_TY_LIST_BASE, n, 0, span_none())
	z := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	f.terminate(bb, MOP_RET, z, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(funcs: [f], list_elems: [MIR_TY_INT], uses_runtime: true)
	)
	expect_true(ir.contains("call void @ms_list_reserve("))?
}

test "a lines walk asks the runtime once for a line and the next offset" {
	var f = mir_func_new(
		"lines_demo",
		false,
		2,
		[MIR_TY_STRING, MIR_TY_INT],
		MIR_TY_INT,
	)
	bb := f.new_block()
	t := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 0, 0, span_none())
	at := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	nx := f.emit(bb, MOP_LOCAL_ADDR, MIR_TY_INT, 1, 0, span_none())
	ex := f.push_extra(at)
	_n := f.push_extra(nx)
	_l := f.emit(bb, MOP_STR_LINE_AT, MIR_TY_STRING, t, ex, span_none())
	z := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	f.terminate(bb, MOP_RET, z, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f], uses_runtime: true))
	expect_true(ir.contains("call void @msrt_string_line_at("))?
}

test "emits MOP_MAP_ELEM_ADDR and stores entry pointer into pointer-backed var local" {
	mty := MIR_TY_MAP_BASE
	var f = mir_func_new("borrow_entry", false, 1, [mty], MIR_TY_VOID)
	f.local_types.append(MIR_TY_STRING)
	f.local_is_ptr = [false, true]

	bb := f.new_block()
	mp := f.emit(bb, MOP_LOCAL_ADDR, mty, 0, 0, span_none())
	kv := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, span_none())
	ep := f.emit(bb, MOP_MAP_ELEM_ADDR, MIR_TY_STRING, mp, kv, span_none())
	_st := f.emit(bb, MOP_LOCAL_STORE, MIR_TY_VOID, 1, ep, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			map_keys: [MIR_TY_INT],
			map_vals: [MIR_TY_STRING],
			uses_runtime: true,
		)
	)
	expect_true(ir.contains("call ptr @.probe_int."))?
	expect_true(ir.contains("define internal ptr @.probe_int."))?
	expect_true(ir.contains("store ptr %v"))?
}

test "a copy of a boxed enum's case with no fields shares the static block, as the drop leaves it alone" {
	enum_ty := MIR_TY_ENUM_BASE
	var f = mir_func_new("copy_demo", false, 0, [enum_ty], MIR_TY_VOID)
	bb := f.new_block()
	_d := f.emit(bb, MOP_DROP, enum_ty, 0, MIR_NONE, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			enums: [
				MirEnum(
					name: "Chain",
					flat_field_types: [MIR_TY_STRING, enum_ty],
					case_flat_offsets: [0, 0],
					case_names: ["End", "Link"],
					boxed: true,
				)
			],
			uses_runtime: true,
		)
	)
	start := ir.index_of("define internal void @.copy_enum.0") or 0
	body := ir.slice(start, ir.length())
	unit := body.slice(body.index_of("c0:") or 0, body.index_of("c1:") or 0)
	expect_true(unit.contains("store ptr %first, ptr %dst"))?
	expect_true(not unit.contains("call ptr @"))?

	payload := body.slice(body.index_of("c1:") or 0, body.index_of("done:") or 0)
	expect_true(payload.contains("call ptr @msrt_alloc"))?
}

test "deduplicates ms_loc_ blocks per (file, line, scope) and skips non-faulting runtime calls" {
	var helper = mir_func_new("helper", false, 0, [], MIR_TY_VOID)
	hbb := helper.new_block()
	helper.terminate(hbb, MOP_RET, 0, 0, span_none())

	var f = mir_func_new("main", false, 0, [MIR_TY_STRING], MIR_TY_VOID)
	bb := f.new_block()
	sp1 := Span(file: 0, start: 2, end: 3)
	sp2 := Span(file: 0, start: 12, end: 13)
	sp3 := Span(file: 0, start: 22, end: 23)
	ex0 := f.push_extra(0)

	// Two calls on line 1: should emit only one ms_loc_ split.
	_c1 := f.emit(bb, MOP_CALL, MIR_TY_VOID, 0, ex0, sp1.clone())
	_c2 := f.emit(bb, MOP_CALL, MIR_TY_VOID, 0, ex0, sp1)

	// Non-faulting runtime call on line 2: should not emit an ms_loc_ split.
	_dr := f.emit(bb, MOP_DROP, MIR_TY_STRING, 0, MIR_NONE, sp2)

	// Call on line 3: should emit a second ms_loc_ split.
	_c3 := f.emit(bb, MOP_CALL, MIR_TY_VOID, 0, ex0, sp3)
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [helper, f],
			uses_runtime: true,
			source_files: ["demo.ms"],
			source_line_starts: [[0, 10, 20]],
		)
	)
	expect_true(ir.contains("call void @msrt_string_free("))?
	expect_true(ir.contains("ms_loc_0:"))?
	expect_true(ir.contains("ms_loc_1:"))?
	expect_true(not ir.contains("ms_loc_2:"))?
}

test "Float32 literals round once directly to IEEE 754 binary32 bits" {
	var f = mir_func_new("f32_lits", false, 0, [], MIR_TY_FLOAT32)
	bb := f.new_block()
	s0 := f.add_string("340282356779733661637539395458142568447.0")
	s1 := f.add_string("3.4028234663852886e+38")
	s2 := f.add_string("1.0000000596046448")
	s3 := f.add_string("1.0000001192092896")
	s4 := f.add_string("7.0064923216240854e-46")
	_v0 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s0, 0, span_none())
	_v1 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s1, 0, span_none())
	_v2 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s2, 0, span_none())
	_v3 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s3, 0, span_none())
	v4 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s4, 0, span_none())
	f.terminate(bb, MOP_RET, v4, 0, span_none())

	ir := emit_llvm_ir(MirModule(funcs: [f]))
	expect_true(ir.contains("bitcast i32 2139095039 to float"))?
	expect_true(ir.contains("bitcast i32 1065353217 to float"))?
	expect_true(ir.contains("bitcast i32 1 to float"))?
	expect_true(not ir.contains("fptrunc double"))?
}

test "opaque or multi-field Decimal extern calls pass by pointer without extractvalue" {
	dec_opaque := MIR_TY_STRUCT_BASE
	dec_inline := MIR_TY_STRUCT_BASE + 1
	var ext_from = mir_func_new(
		"msstd_decimal_from_int",
		false,
		1,
		[MIR_TY_INT],
		dec_opaque,
	)
	ext_from.is_extern = true

	var ext_str = mir_func_new(
		"msstd_decimal_to_string",
		false,
		1,
		[dec_opaque],
		MIR_TY_STRING,
	)
	ext_str.is_extern = true

	var ext_cmp = mir_func_new(
		"msstd_decimal_compare",
		false,
		2,
		[dec_inline, dec_inline],
		MIR_TY_INT,
	)
	ext_cmp.is_extern = true

	var f = mir_func_new("dec_caller", false, 1, [dec_inline], MIR_TY_STRING)
	bb := f.new_block()
	n := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(42), 0, span_none())
	ex0 := f.push_extra(1)
	_a0 := f.push_extra(n)
	d := f.emit(bb, MOP_CALL, dec_opaque, 0, ex0, span_none())
	ex1 := f.push_extra(1)
	_a1 := f.push_extra(d)
	s := f.emit(bb, MOP_CALL, MIR_TY_STRING, 1, ex1, span_none())
	p0 := f.emit(bb, MOP_LOCAL_LOAD, dec_inline, 0, 0, span_none())
	ex2 := f.push_extra(2)
	_a2 := f.push_extra(p0)
	_a3 := f.push_extra(p0)
	_c := f.emit(bb, MOP_CALL, MIR_TY_INT, 2, ex2, span_none())
	f.terminate(bb, MOP_RET, s, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [ext_from, ext_str, ext_cmp, f],
			structs: [
				MirStruct(
					name: "Decimal",
					field_types: [],
					is_word: true,
				),
				MirStruct(
					name: "DecimalInline",
					field_types: [
						MIR_TY_INT, MIR_TY_INT, MIR_TY_INT
					],
					is_word: true,
				),
			],
			uses_runtime: true,
		)
	)
	expect_true(not ir.contains("extractvalue %struct.Decimal"))?
	expect_true(not ir.contains("insertvalue %struct.Decimal"))?
	expect_true(ir.contains("declare void @msstd_decimal_from_int(i64, ptr)"))?
	expect_true(ir.contains("declare void @msstd_decimal_to_string(ptr, ptr)"))?
	expect_true(ir.contains("declare i64 @msstd_decimal_compare(ptr, ptr)"))?
}

test "emits line 0 and NO_FILE in MsLineEntry for synthetic span_none() calls" {
	var target = mir_func_new("forever", false, 0, [], MIR_TY_VOID)
	target.span = Span(file: 0, start: 12, end: 18)

	tbb := target.new_block()
	target.terminate(tbb, MOP_RET, 0, 0, span_none())

	var shim = mir_func_new("forever.grow", false, 0, [], MIR_TY_VOID)
	shim.span = Span(file: 0, start: 12, end: 18)

	sbb := shim.new_block()
	ex0 := shim.push_extra(0)
	_c := shim.emit(sbb, MOP_CALL, MIR_TY_VOID, 0, ex0, span_none())
	shim.terminate(sbb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [target, shim],
			uses_runtime: true,
			source_files: ["demo.ms"],
			source_line_starts: [[0, 10, 20]],
		)
	)
	expect_true(
		ir.contains(
			"%MsLineEntry { ptr blockaddress(@ms_fn_forever.grow, %ms_loc_0), i32 0, i32 4294967295 }"
		)
	)?
	expect_true(ir.contains("!DILocation(line: 0, column: 1, scope:"))?
}

test "attaches MOP_STR_SCALAR_AT line entry to sa_slow trap block" {
	var f = mir_func_new(
		"scalar_at_demo",
		false,
		2,
		[MIR_TY_STRING, MIR_TY_INT],
		MIR_TY_INT,
	)
	f.span = Span(file: 0, start: 2, end: 8)

	bb := f.new_block()
	t := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 0, 0, span_none())
	off := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	def := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	ex := f.push_extra(off)
	_d := f.push_extra(def)
	_h := f.push_extra(def)
	r := f.emit(
		bb,
		MOP_STR_SCALAR_AT,
		MIR_TY_INT,
		t,
		ex,
		Span(file: 0, start: 22, end: 28),
	)
	f.terminate(bb, MOP_RET, r, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			uses_runtime: true,
			source_files: ["demo.ms"],
			source_line_starts: [[0, 10, 20]],
		)
	)
	expect_true(
		ir.contains(
			f"%MsLineEntry \{ ptr blockaddress(@ms_fn_scalar_at_demo, %sa_slow{r}), i32 3, i32 "
		)
	)?
	expect_true(not ir.contains("ms_loc_0:"))?
}

test "excludes __fnref_ adapters from fault trace tables and inlined scopes" {
	var scale = mir_func_new("m0__scale", false, 0, [], MIR_TY_VOID)
	scale.span = Span(file: 0, start: 12, end: 17)

	sbb := scale.new_block()
	scale.terminate(sbb, MOP_RET, 0, 0, span_none())

	// Standalone __fnref_ adapter with no inlined scopes: emits a size-0 sentinel and
	// no line entries or string-table name.
	var adapter = mir_func_new("__fnref_m0__scale", false, 0, [], MIR_TY_VOID)
	adapter.span = Span(file: 0, start: 12, end: 17)

	abb := adapter.new_block()
	aex := adapter.push_extra(0)
	_ac := adapter.emit(
		abb,
		MOP_CALL,
		MIR_TY_VOID,
		0,
		aex,
		Span(file: 0, start: 12, end: 17),
	)
	adapter.terminate(abb, MOP_RET, 0, 0, span_none())

	// Caller with an inlined __fnref_ scope (scope 1) and an inlined callee under it
	// (scope 2): __fnref_ must be bypassed so both the call inside __fnref_ and the
	// nested callee attribute directly to apply's call site on line 3.
	var apply = mir_func_new("apply.spec0", false, 0, [], MIR_TY_VOID)
	apply.span = Span(file: 0, start: 22, end: 27)
	apply.scopes = [
		MirScope("__fnref_m0__scale", 0, 0, Span(file: 0, start: 22, end: 27)),
		MirScope("m0__scale", 0, 1, Span(file: 0, start: 12, end: 17)),
	]

	pbb := apply.new_block()
	pex := apply.push_extra(0)
	c1 := apply.emit(
		pbb,
		MOP_CALL,
		MIR_TY_VOID,
		0,
		pex,
		Span(file: 0, start: 12, end: 17),
	)
	apply.set_scope(c1, 1)

	c2 := apply.emit(
		pbb,
		MOP_CALL,
		MIR_TY_VOID,
		0,
		pex,
		Span(file: 0, start: 32, end: 37),
	)
	apply.set_scope(c2, 2)
	apply.terminate(pbb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [scale, adapter, apply],
			uses_runtime: true,
			source_files: ["demo.ms"],
			source_line_starts: [[0, 10, 20, 30]],
		)
	)
	expect_true(
		ir.contains(
			"%MsFuncEntry { ptr @ms_fn___fnref_m0__scale, i32 0, i32 0, i32 0, i32 0 }"
		)
	)?
	expect_true(not ir.contains("blockaddress(@ms_fn___fnref_m0__scale"))?
	expect_true(not ir.contains(".fnref_"))?

	// Only 1 scope entry (for m0__scale) with parent 0 and call_line 3 (from apply).
	expect_true(ir.contains("@.ms_tbl_scopes = private constant [1 x %MsScopeEntry]"))?
	expect_true(ir.contains(", i32 0, i32 3 }"))?

	// c1 (inside __fnref_ scope) resolved to apply's line 3 with scope 0; c2 (inside
	// m0__scale scope) kept line 4 with scope 1.
	expect_true(
		ir.contains(
			"@.ms_tbl_lscopes = private constant [2 x i32] [i32 0, i32 1]"
		)
	)?
	expect_true(
		ir.contains(
			"%MsLineEntry { ptr blockaddress(@ms_fn_apply.spec0, %ms_loc_0), i32 3, i32 "
		)
	)?
	expect_true(
		ir.contains(
			"%MsLineEntry { ptr blockaddress(@ms_fn_apply.spec0, %ms_loc_1), i32 4, i32 "
		)
	)?
}

test "excludes __bm_ adapters and stack-check stubs from fault trace tables" {
	var body = mir_func_new("m0__fat.body", false, 0, [], MIR_TY_VOID)
	body.span = Span(file: 0, start: 12, end: 17)

	bbb := body.new_block()
	body.terminate(bbb, MOP_RET, 0, 0, span_none())

	// Stack-check stub (`tail_callee >= 0`): emits a size-0 sentinel and no line
	// entries.
	var stub = mir_func_new("m0__fat", false, 0, [], MIR_TY_VOID)
	stub.span = Span(file: 0, start: 12, end: 17)
	stub.tail_callee = 0

	sbb := stub.new_block()
	sex := stub.push_extra(0)
	_sc := stub.emit(sbb, MOP_CALL, MIR_TY_VOID, 0, sex, span_none())
	stub.terminate(sbb, MOP_RET, 0, 0, span_none())

	// Standalone bound-method adapter (`__bm_*`): emits a size-0 sentinel and no `.bm_`
	// name.
	var bm = mir_func_new("__bm_977", false, 0, [], MIR_TY_VOID)
	bm.span = Span(file: 0, start: 22, end: 27)

	bmbb := bm.new_block()
	bmex := bm.push_extra(0)
	_bmc := bm.emit(
		bmbb,
		MOP_CALL,
		MIR_TY_VOID,
		0,
		bmex,
		Span(file: 0, start: 22, end: 27),
	)
	bm.terminate(bmbb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [body, stub, bm],
			uses_runtime: true,
			source_files: ["demo.ms"],
			source_line_starts: [[0, 10, 20, 30]],
		)
	)
	expect_true(
		ir.contains(
			"%MsFuncEntry { ptr @ms_fn_m0__fat, i32 1048576, i32 0, i32 0, i32 0 }"
		)
	)?
	expect_true(not ir.contains("blockaddress(@ms_fn_m0__fat,"))?
	expect_true(
		ir.contains(
			"%MsFuncEntry { ptr @ms_fn___bm_977, i32 0, i32 0, i32 0, i32 0 }"
		)
	)?
	expect_true(not ir.contains("blockaddress(@ms_fn___bm_977"))?
	expect_true(not ir.contains(".bm_977"))?
}

test "untags closure env pointers in MOP_MAP_UPDATE and MOP_LIST_SORT_CMP" {
	var step = mir_func_new("step", false, 2, [MIR_TY_INT, MIR_TY_INT], MIR_TY_INT)
	sbb := step.new_block()
	sv := step.emit(sbb, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, span_none())
	step.terminate(sbb, MOP_RET, sv, 0, span_none())

	var cmp = mir_func_new(
		"cmp",
		false,
		3,
		[MIR_TY_INT, MIR_TY_INT, MIR_TY_INT],
		MIR_TY_INT,
	)
	cbb := cmp.new_block()
	cz := cmp.add_int(0)
	cv := cmp.emit(cbb, MOP_ICONST, MIR_TY_INT, cz, 0, span_none())
	cmp.terminate(cbb, MOP_RET, cv, 0, span_none())

	map_ty := MIR_TY_MAP_BASE
	list_ty := MIR_TY_LIST_BASE
	fn_ty := MIR_TY_FN_BASE
	var f = mir_func_new("main", false, 1, [fn_ty, map_ty, list_ty], MIR_TY_VOID)
	bb := f.new_block()
	c0 := f.add_int(0)
	k := f.emit(bb, MOP_ICONST, MIR_TY_INT, c0, 0, span_none())
	init_v := f.emit(bb, MOP_ICONST, MIR_TY_INT, c0, 0, span_none())
	m_ptr := f.emit(bb, MOP_LOCAL_ADDR, map_ty, 1, 0, span_none())
	clo_step := f.emit(bb, MOP_CLOSURE, fn_ty, 0, MIR_NONE, span_none())
	uex := f.push_extra(k)
	_i := f.push_extra(init_v)
	_c := f.push_extra(clo_step)
	_u := f.emit(bb, MOP_MAP_UPDATE, MIR_TY_VOID, m_ptr, uex, span_none())
	l_ptr := f.emit(bb, MOP_LOCAL_ADDR, list_ty, 2, 0, span_none())
	clo_cmp := f.emit(bb, MOP_CLOSURE, fn_ty, 1, MIR_NONE, span_none())
	_s1 := f.emit(bb, MOP_LIST_SORT_CMP, MIR_TY_VOID, l_ptr, clo_cmp, span_none())
	p_cmp := f.emit(bb, MOP_LOCAL_LOAD, fn_ty, 0, 0, span_none())
	_s2 := f.emit(bb, MOP_LIST_SORT_CMP, MIR_TY_VOID, l_ptr, p_cmp, span_none())
	f.terminate(bb, MOP_RET, 0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [step, cmp, f],
			uses_runtime: true,
			map_keys: [MIR_TY_INT],
			map_vals: [MIR_TY_INT],
			list_elems: [MIR_TY_INT],
		)
	)
	expect_true(ir.contains("= and i64 %mepi"))?
	expect_true(ir.contains("= and i64 %scei"))?
	expect_true(ir.contains("= and i64 %epi, -2"))?
}

test "emit_llvm_cgus keeps unaffected per-file IR byte-identical across edits and reordering" {
	fn build_two_file(swap Bool, b_val Int) MirModule {
		fa_idx := if swap { 1 } else { 0 }
		fb_idx := if swap { 0 } else { 1 }
		files := if swap { ["src/b.ms", "src/a.ms"] } else { ["src/a.ms", "src/b.ms"] }
		a_prefix := f"m{fa_idx}__"
		b_prefix := f"m{fb_idx}__"
		var fa = mir_func_new(f"{a_prefix}helper", false, 1, [MIR_TY_INT], MIR_TY_INT)
		fa.span = Span(file: fa_idx.to_uint32() or 0, start: 0, end: 10)

		abb := fa.new_block()
		p0 := fa.emit(abb, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, fa.span.clone())
		c1 := fa.emit(abb, MOP_ICONST, MIR_TY_INT, fa.add_int(1), 0, fa.span.clone())
		sum := fa.emit(abb, MOP_ADD_CHK, MIR_TY_INT, p0, c1, fa.span.clone())
		fa.terminate(abb, MOP_RET, sum, 0, fa.span.clone())

		var fb = mir_func_new(f"{b_prefix}entry_b", false, 0, [], MIR_TY_INT)
		fb.span = Span(file: fb_idx.to_uint32() or 0, start: 0, end: 10)

		bbb := fb.new_block()
		bv := fb.emit(
			bbb,
			MOP_ICONST,
			MIR_TY_INT,
			fb.add_int(b_val),
			0,
			fb.span.clone(),
		)
		ex := fb.push_extra(1)
		_ea := fb.push_extra(bv)
		callee_idx := if swap { 1 } else { 0 }
		res := fb.emit(
			bbb,
			MOP_CALL,
			MIR_TY_INT,
			callee_idx.to_uint32() or 0,
			ex,
			fb.span.clone(),
		)
		fb.terminate(bbb, MOP_RET, res, 0, fb.span.clone())

		var fm = mir_func_new("main", false, 0, [], MIR_TY_INT)
		fm.span = Span(file: fb_idx.to_uint32() or 0, start: 12, end: 20)

		mbb := fm.new_block()
		mex := fm.push_extra(0)
		b_idx := if swap { 0 } else { 1 }
		mv := fm.emit(
			mbb,
			MOP_CALL,
			MIR_TY_INT,
			b_idx.to_uint32() or 0,
			mex,
			fm.span.clone(),
		)
		fm.terminate(mbb, MOP_RET, mv, 0, fm.span.clone())

		funcs := if swap { [fb, fa, fm] } else { [fa, fb, fm] }
		return MirModule(
			funcs: funcs,
			uses_runtime: true,
			source_files: files,
			source_line_starts: [[0, 12], [0, 12]],
		)
	}

	m1 := build_two_file(false, 41)
	p1 := build_cgu_plan(m1, true)
	o1 := emit_llvm_cgus(m1, p1)
	m2 := build_two_file(true, 99)
	p2 := build_cgu_plan(m2, true)
	o2 := emit_llvm_cgus(m2, p2)
	expect_true(p1.cgus.length() == 3)?
	expect_true(p2.cgus.length() == 3)?
	expect_true(o1.cgu_irs.length() == 3)?
	expect_true(o1.table_symbols.length() == 3)?
	expect_true(
		o1.tables_set_ir.contains(
			"@ms_tables = constant { i32, i32, [3 x ptr] } { i32 4, i32 3,"
		)
	)?

	// CGU 1 is `src/a.ms` (sorted alphabetically) in both plans, and its LLVM IR
	// must be byte-for-byte identical despite editing `src/b.ms` and swapping order.
	expect_true(p1.cgus[1].name == "src/a.ms")?
	expect_true(p2.cgus[1].name == "src/a.ms")?
	expect_true(o1.cgu_irs[1] == o2.cgu_irs[1])?
	expect_true(o1.cgu_irs[2] != o2.cgu_irs[2])?
	expect_true(o1.cgu_irs[0].contains("@ms_tables = external constant i8"))?
	expect_true(o1.cgu_irs[0].contains("define i32 @main("))?
}

test "move-receiver interface vtable thunk frees heap box while borrowed method does not" {
	iface_ty := MIR_TY_STRUCT_BASE + 0
	box_ty := MIR_TY_STRUCT_BASE + 1
	var iface_close = mir_func_new("Sink__close", false, 1, [iface_ty], MIR_TY_VOID)
	iface_close.is_extern = true

	var iface_peek = mir_func_new("Sink__peek", false, 1, [iface_ty], MIR_TY_INT)
	iface_peek.is_extern = true

	var box_close = mir_func_new("Box__close", false, 1, [box_ty], MIR_TY_VOID)
	box_close.recv_move = true

	cb := box_close.new_block()
	box_close.terminate(cb, MOP_RET, MIR_NONE, 0, span_none())

	var box_peek = mir_func_new("Box__peek", false, 1, [box_ty], MIR_TY_INT)
	pb := box_peek.new_block()
	zero := box_peek.emit(
		pb,
		MOP_ICONST,
		MIR_TY_INT,
		box_peek.add_int(0),
		0,
		span_none(),
	)
	box_peek.terminate(pb, MOP_RET, zero, 0, span_none())

	var caller = mir_func_new("use_box", true, 1, [box_ty], MIR_TY_VOID)
	bb := caller.new_block()
	bval := caller.emit(bb, MOP_LOCAL_LOAD, box_ty, 0, 0, span_none())
	_boxed := caller.emit(bb, MOP_IFACE_BOX, iface_ty, bval, 0, span_none())
	caller.terminate(bb, MOP_RET, MIR_NONE, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [iface_close, iface_peek, box_close, box_peek, caller],
			structs: [
				MirStruct(
					name: "Sink",
					field_types: [],
					is_iface: true,
					iface_methods: [0, 1],
				),
				MirStruct(name: "Box", field_types: [MIR_TY_INT]),
			],
			uses_runtime: true,
		)
	)
	expect_true(
		ir.contains(
			"call void @ms_fn_Box__close(%struct.Box %sv)\n  call void @msrt_free(ptr %self)\n  ret void"
		)
	)?
	expect_true(ir.contains("call i64 @ms_fn_Box__peek(%struct.Box %sv)\n  ret i64 %r"))?
}

test "foreign is_word struct does not emit msrt_obj_drop on MOP_DROP" {
	foreign_ty := MIR_TY_STRUCT_BASE + 0
	var f = mir_func_new("drop_foreign", true, 1, [foreign_ty], MIR_TY_VOID)
	bb := f.new_block()
	_d := f.emit(bb, MOP_DROP, foreign_ty, 0, MIR_NONE, span_none())
	f.terminate(bb, MOP_RET, MIR_NONE, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [f],
			structs: [
				MirStruct(
					name: "CHandle",
					field_types: [MIR_TY_INT],
					is_word: true,
					is_foreign: true,
				)
			],
			uses_runtime: true,
		)
	)
	expect_true(not ir.contains("call void @msrt_obj_drop(ptr %dw_d"))?
}

test "block parameters become phis that name the block each edge leaves from" {
	ir := emit_llvm_ir(sum_loop_module())
	expect_true(ir.contains("= phi i64 [ %v"))?
	expect_true(ir.contains("%bb0 ]"))?
	expect_true(ir.contains("%bb2 ]"))?
}

test "emit_llvm_ir indexes boxed vtables across many MOP_IFACE_IS checks" {
	iface_ty := MIR_TY_STRUCT_BASE + 0
	a_ty := MIR_TY_STRUCT_BASE + 1
	b_ty := MIR_TY_STRUCT_BASE + 2
	var iface_tag = mir_func_new("Show__tag", false, 1, [iface_ty], MIR_TY_INT)
	iface_tag.is_extern = true

	var a_tag = mir_func_new("A__tag", false, 1, [a_ty], MIR_TY_INT)
	ab := a_tag.new_block()
	a0 := a_tag.emit(ab, MOP_ICONST, MIR_TY_INT, a_tag.add_int(1), 0, span_none())
	a_tag.terminate(ab, MOP_RET, a0, 0, span_none())

	var f = mir_func_new("check_many", true, 1, [a_ty], MIR_TY_INT)
	bb := f.new_block()
	av := f.emit(bb, MOP_LOCAL_LOAD, a_ty, 0, 0, span_none())
	boxed := f.emit(bb, MOP_IFACE_BOX, iface_ty, av, 0, span_none())

	for _i in 0..200 {
		_is_a := f.emit(bb, MOP_IFACE_IS, MIR_TY_BOOL, boxed, a_ty, span_none())
		_is_b := f.emit(bb, MOP_IFACE_IS, MIR_TY_BOOL, boxed, b_ty, span_none())
	}

	ret0 := f.emit(bb, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, span_none())
	f.terminate(bb, MOP_RET, ret0, 0, span_none())

	ir := emit_llvm_ir(
		MirModule(
			funcs: [iface_tag, a_tag, f],
			structs: [
				MirStruct(
					name: "Show",
					field_types: [],
					is_iface: true,
					iface_methods: [0],
				),
				MirStruct(name: "A", field_types: [MIR_TY_INT]),
				MirStruct(name: "B", field_types: [MIR_TY_INT]),
			],
			uses_runtime: true,
		)
	)
	expect_true(ir.contains(f", @.vtable.{a_ty}.0"))?
	expect_true(ir.contains(" = add i1 false, false"))?
}

test "a faulting list read that branches to the leaving exit names the block it leaves from" {
	// The exit takes a block parameter, so the fault path is an edge its phi must list.
	var f = mir_func_new("read_or_leave", true, 1, [MIR_TY_LIST_BASE], MIR_TY_INT)
	sp := f.spans[0].clone()
	entry := f.new_block()
	head := f.new_block()
	leave := f.new_block()
	done := f.new_block()
	zero := f.emit(entry, MOP_ICONST, MIR_TY_INT, f.add_int(0), 0, sp.clone())
	f.terminate(entry, MOP_JMP, head, 0, sp.clone())
	f.set_edge_args(f.blocks[entry.to_int()].term, 0, [zero])

	i := f.emit(head, MOP_BLOCK_PARAM, MIR_TY_INT, 0, 0, sp.clone())
	xs := f.emit(head, MOP_LOCAL_LOAD, MIR_TY_LIST_BASE, 0, 0, sp.clone())
	got := f.emit(head, MOP_LIST_GET, MIR_TY_INT, xs, i, sp.clone())
	fault := f.emit(head, MOP_UNWINDING, MIR_TY_BOOL, 0, 0, sp.clone())
	ex := f.push_extra(leave)
	void f.push_extra(done)
	f.terminate(head, MOP_BRIF, fault, ex, sp.clone())
	f.set_edge_args(f.blocks[head.to_int()].term, 0, [i])

	q := f.emit(leave, MOP_BLOCK_PARAM, MIR_TY_INT, 0, 0, sp.clone())
	f.blocks[leave.to_int()].leaves = true
	f.terminate(leave, MOP_RET, q, 0, sp.clone())
	f.terminate(done, MOP_RET, got, 0, sp)

	ir := emit_llvm_ir(
		MirModule(funcs: [f], uses_runtime: true, list_elems: [MIR_TY_INT])
	)
	phis := ir.lines().filter(
		ln => (ln.contains("= phi i64 [ %v") and ln.contains(", %trap"))
	)
	expect_true(phis.length() == 1)?
}
