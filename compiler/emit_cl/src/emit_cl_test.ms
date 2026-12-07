// ms: allow_effect ffi
// ms: allow_effect std.env.read

// Unit and object-emission tests for the Cranelift Debug backend.
import (
	Bytes from "@std/bytes.ms",
	parse from "@std/data/json.ms",
	environment from "@std/os/env.ms",
	expect_equal, expect_true from "@std/test/test.ms",

	TY_ERROR_VAL,
	align_shift,
	align_up,
	has_sret,
	is_extern_direct,
	is_scalar_ty,
	type_layout from "./cl_abi.ms",
	emit_static_data, type_desc_data_id from "./cl_data.ms",
	CL_F64,
	CL_FEQ,
	CL_FUGE,
	CL_I16,
	CL_I32,
	CL_I64,
	CL_I8,
	CL_RELOC_DATA,
	CL_RELOC_FUNC,
	CL_UADD_OVF,
	CL_UMUL_OVF,
	ms_cl_free,
	ms_cl_load,
	ms_cl_new from "./cl_ffi.ms",
	build_line_table from "./cl_rt.ms",
	emit_cl_tables_set from "./cl_tables.ms",
	emit_cl_cgu,
	emit_cl_common_cgu,
	emit_cranelift_object,
	emit_cranelift_object_with_debug from "./emit_cl.ms",
	build_cgu_plan from "@mir/cgu.ms",
	MIR_NONE,
	MIR_TY_BOOL,
	MIR_TY_BYTES,
	MIR_TY_ENUM_BASE,
	MIR_TY_FLOAT32,
	MIR_TY_FLOAT64,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_LIST_BASE,
	MIR_TY_MAP_BASE,
	MIR_TY_NULLABLE_BASE,
	MIR_TY_PROMISE_BASE,
	MIR_TY_RESULT_BASE,
	MIR_TY_STRING,
	MIR_TY_STRUCT_BASE,
	MIR_TY_UINT64,
	MIR_TY_UINT8,
	MIR_TY_VOID,
	MOP_ADD_CHK,
	MOP_BCONST,
	MOP_CALL,
	MOP_CAST,
	MOP_DROP,
	MOP_FCONST,
	MOP_FIELD_GET,
	MOP_ICONST,
	MOP_IFACE_BOX,
	MOP_IFACE_CALL,
	MOP_JMP,
	MOP_LIST_LEN,
	MOP_LIST_NEW,
	MOP_LOCAL_ADDR,
	MOP_LOCAL_LOAD,
	MOP_LOCAL_STORE,
	MOP_MAP_LEN,
	MOP_MAP_NEW,
	MOP_NULLABLE_UNWRAP,
	MOP_NULLABLE_WRAP,
	MOP_PTR_STORE,
	MOP_RES_IS_OK,
	MOP_RES_OK,
	MOP_RET,
	MOP_SCONST,
	MOP_STRUCT_INIT,
	MOP_STR_JOIN,
	MOP_STR_JOIN_GROW,
	MOP_VALUE_COPY,
	MirEnum,
	MirModule,
	MirStruct,
	mir_func_new from "@mir/mir.ms",
	sum_loop_module from "@mir/mir_fixtures.ms",
	NS_ADDR_IN,
	NS_ADDR_MUT,
	NS_ERR_SLOT,
	NS_HAS_RAW,
	NS_SHAPE,
	NS_STR_IN,
	NS_STR_MUT,
	NS_VALUE from "@natives/native_sig_types.ms",
)

test "cl_ffi constants match cranelift.h" {
	expect_equal(CL_I8, 0)?
	expect_equal(CL_I16, 1)?
	expect_equal(CL_I32, 2)?
	expect_equal(CL_I64, 3)?
	expect_equal(CL_F64, 5)?
	expect_equal(CL_UADD_OVF, 1)?
	expect_equal(CL_UMUL_OVF, 5)?
	expect_equal(CL_FEQ, 0)?
	expect_equal(CL_FUGE, 13)?
	expect_equal(CL_RELOC_FUNC, 0)?
	expect_equal(CL_RELOC_DATA, 1)?
}

test "cl_abi C-ABI layouts match runtime structs" {
	mod := MirModule(
		funcs: [],
		structs: [
			MirStruct(
				name: "Mixed",
				field_types: [MIR_TY_BOOL, MIR_TY_INT, MIR_TY_UINT8],
			),
			MirStruct(name: "Empty", field_types: []),
			MirStruct(
				name: "Reader",
				field_types: [],
				is_iface: true,
				iface_methods: [],
			),
		],
		enums: [
			MirEnum(
				name: "Shape",
				flat_field_types: [MIR_TY_INT, MIR_TY_STRING],
				case_flat_offsets: [0, 1],
			)
		],
		list_elems: [MIR_TY_INT],
		map_keys: [MIR_TY_STRING],
		map_vals: [MIR_TY_INT],
	)
	expect_equal(align_up(1, 8), 8)?
	expect_equal(align_shift(8), 3)?
	expect_true(is_scalar_ty(MIR_TY_INT))?
	expect_true(is_scalar_ty(MIR_TY_FLOAT64))?
	expect_true(not is_scalar_ty(MIR_TY_STRING))?
	expect_true(not is_scalar_ty(MIR_TY_VOID))?
	expect_true(is_extern_direct(MIR_TY_VOID))?
	expect_true(has_sret(MIR_TY_STRING))?
	expect_true(not has_sret(MIR_TY_INT))?
	expect_equal(type_layout(mod, MIR_TY_BOOL).size, 1)?
	expect_equal(type_layout(mod, MIR_TY_INT8).size, 1)?
	expect_equal(type_layout(mod, MIR_TY_INT16).size, 2)?
	expect_equal(type_layout(mod, MIR_TY_INT32).size, 4)?
	expect_equal(type_layout(mod, MIR_TY_FLOAT32).size, 4)?
	expect_equal(type_layout(mod, MIR_TY_INT).size, 8)?
	expect_equal(type_layout(mod, MIR_TY_FLOAT64).size, 8)?

	// Runtime builtins
	expect_equal(type_layout(mod, MIR_TY_STRING).size, 16)?
	expect_equal(type_layout(mod, TY_ERROR_VAL).size, 16)?
	expect_equal(type_layout(mod, MIR_TY_BYTES).size, 24)?
	expect_equal(type_layout(mod, MIR_TY_LIST_BASE).size, 24)?
	expect_equal(type_layout(mod, MIR_TY_MAP_BASE).size, 56)?

	// Structs & interfaces
	mixed := type_layout(mod, MIR_TY_STRUCT_BASE)
	expect_equal(mixed.size, 24)?
	expect_equal(mixed.align, 8)?
	expect_equal(mixed.offsets[0], 0)?
	expect_equal(mixed.offsets[1], 8)?
	expect_equal(mixed.offsets[2], 16)?

	empty_st := type_layout(mod, MIR_TY_STRUCT_BASE + 1)
	expect_equal(empty_st.size, 0)?
	expect_equal(empty_st.align, 1)?

	iface_st := type_layout(mod, MIR_TY_STRUCT_BASE + 2)
	expect_equal(iface_st.size, 16)?
	expect_equal(iface_st.align, 8)?

	// Enum { i32 tag, Int, MsString }
	en := type_layout(mod, MIR_TY_ENUM_BASE)
	expect_equal(en.size, 32)?
	expect_equal(en.align, 8)?
	expect_equal(en.offsets[0], 0)?
	expect_equal(en.offsets[1], 8)?
	expect_equal(en.offsets[2], 16)?

	// Nullable[Int] and Nullable[Bool]
	ni := type_layout(mod, MIR_TY_NULLABLE_BASE + MIR_TY_INT)
	expect_equal(ni.size, 16)?
	expect_equal(ni.offsets[0], 0)?
	expect_equal(ni.offsets[1], 8)?

	nb := type_layout(mod, MIR_TY_NULLABLE_BASE + MIR_TY_BOOL)
	expect_equal(nb.size, 2)?
	expect_equal(nb.offsets[0], 0)?
	expect_equal(nb.offsets[1], 1)?

	// Result[Int, String] and Result[Void, String]
	rmod := MirModule(
		funcs: [],
		result_oks: [MIR_TY_INT, MIR_TY_VOID],
		result_errs: [MIR_TY_STRING, MIR_TY_STRING],
	)
	ri := type_layout(rmod, MIR_TY_RESULT_BASE)
	expect_equal(ri.size, 32)?
	expect_equal(ri.offsets[0], 0)?
	expect_equal(ri.offsets[1], 8)?
	expect_equal(ri.offsets[2], 16)?

	rv := type_layout(rmod, MIR_TY_RESULT_BASE + 1)
	expect_equal(rv.size, 24)?
	expect_equal(rv.offsets[0], 0)?
	expect_equal(rv.offsets[1], 1)?
	expect_equal(rv.offsets[2], 8)?
}

test "emit_cranelift_object emits valid object for aggregates and runtime" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	var f = mir_func_new("main", true, 0, [], MIR_TY_INT)
	b0 := f.new_block()
	c1 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(20), 0, f.spans[0].clone())
	c2 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(22), 0, f.spans[0].clone())
	sum := f.emit(b0, MOP_ADD_CHK, MIR_TY_INT, c1, c2, f.spans[0].clone())
	_fv := f.emit(
		b0,
		MOP_FCONST,
		MIR_TY_FLOAT64,
		f.add_string("3.14"),
		0,
		f.spans[0].clone(),
	)
	_sv := f.emit(
		b0,
		MOP_SCONST,
		MIR_TY_STRING,
		f.add_string("hello"),
		0,
		f.spans[0].clone(),
	)
	lst := f.emit(b0, MOP_LIST_NEW, MIR_TY_LIST_BASE, 0, 0, f.spans[0].clone())
	_ll := f.emit(b0, MOP_LIST_LEN, MIR_TY_INT, lst, 0, f.spans[0].clone())
	mp := f.emit(b0, MOP_MAP_NEW, MIR_TY_MAP_BASE, 0, 0, f.spans[0].clone())
	_ml := f.emit(b0, MOP_MAP_LEN, MIR_TY_INT, mp, 0, f.spans[0].clone())
	nw := f.emit(
		b0,
		MOP_NULLABLE_WRAP,
		MIR_TY_NULLABLE_BASE + MIR_TY_INT,
		sum,
		0,
		f.spans[0].clone(),
	)
	nu := f.emit(b0, MOP_NULLABLE_UNWRAP, MIR_TY_INT, nw, 0, f.spans[0].clone())
	ro := f.emit(b0, MOP_RES_OK, MIR_TY_RESULT_BASE, nu, 0, f.spans[0].clone())
	_rok := f.emit(b0, MOP_RES_IS_OK, MIR_TY_BOOL, ro, 0, f.spans[0].clone())
	ex := f.push_extra(1)
	_e1 := f.push_extra(nu)
	_st := f.emit(b0, MOP_STRUCT_INIT, MIR_TY_STRUCT_BASE, 0, ex, f.spans[0].clone())
	f.terminate(b0, MOP_RET, nu, 0, f.spans[0].clone())

	mod := MirModule(
		funcs: [f],
		structs: [MirStruct(name: "Box", field_types: [MIR_TY_INT])],
		uses_runtime: true,
		list_elems: [MIR_TY_INT],
		map_keys: [MIR_TY_STRING],
		result_oks: [MIR_TY_INT],
		result_errs: [MIR_TY_STRING],
		map_vals: [MIR_TY_INT],
	)
	obj_res := emit_cranelift_object(cl_lib, mod)
	expect_true(not obj_res.is_error())?

	obj := obj_res.get()
	expect_true(obj.length() > 100)?

	// ELF magic 0x7f 'E' 'L' 'F' on Linux
	expect_equal(obj.get(0), 127)?
	expect_equal(obj.get(1), 69)?
	expect_equal(obj.get(2), 76)?
	expect_equal(obj.get(3), 70)?
}

fn bytes_contains_ascii(hay Bytes, needle String) Bool {
	nb := needle.view_bytes()
	nlen := nb.length()
	hlen := hay.length()
	if nlen == 0 or nlen > hlen { return false }

	for i in 0..(hlen - nlen + 1) {
		var matched = true

		for j in 0..nlen {
			if hay.get(i + j) != nb.get(j) {
				matched = false
				break
			}
		}

		if matched { return true }
	}

	return false
}

test "exact float literal parsing avoids ULP drift" {
	expect_equal(f"{"1.5e-3".replace("_", "").parse_float() or 0.0}", "0.0015")?
	expect_equal(f"{"1.0e-10".replace("_", "").parse_float() or 0.0}", "1e-10")?
	expect_equal(
		f"{"1.23456789e15".replace("_", "").parse_float() or 0.0}",
		"1234567890000000",
	)?
	expect_equal(f"{"1_000.25".replace("_", "").parse_float() or 0.0}", "1000.25")?
}

test "emit_cranelift_object_with_debug emits DWARF .debug_line section" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	src := "fn main() Int {\n\tx := 40 + 2\n\treturn x\n}\n"
	lt := build_line_table(src)
	expect_equal(lt.starts.length(), 5)?
	expect_equal(lt.starts[0], 0)?
	expect_equal(lt.starts[1], 16)?

	var f = mir_func_new("main", true, 0, [], MIR_TY_INT)
	b0 := f.new_block()
	var sp1 = f.spans[0].clone()
	sp1.start = 17
	sp1.end = 19

	var sp2 = f.spans[0].clone()
	sp2.start = 22
	sp2.end = 23

	var sp3 = f.spans[0].clone()
	sp3.start = 17
	sp3.end = 23

	var sp4 = f.spans[0].clone()
	sp4.start = 29
	sp4.end = 37

	c1 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(40), 0, sp1)
	c2 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(2), 0, sp2)
	sum := f.emit(b0, MOP_ADD_CHK, MIR_TY_INT, c1, c2, sp3)
	f.terminate(b0, MOP_RET, sum, 0, sp4)

	mod := MirModule(funcs: [f], uses_runtime: false)
	obj_res := emit_cranelift_object_with_debug(
		cl_lib,
		mod,
		"/tmp",
		["/tmp/probe.ms"],
		[src],
	)
	expect_true(not obj_res.is_error())?

	obj := obj_res.get()
	expect_true(bytes_contains_ascii(obj, ".debug_line"))?
	expect_true(bytes_contains_ascii(obj, ".debug_info"))?
}

test "MsTypeDesc registers distinct descriptors for Nullable, Result, and Promise" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	ty_opt_i := MIR_TY_NULLABLE_BASE + MIR_TY_INT
	ty_res_i := MIR_TY_RESULT_BASE
	ty_prom_i := MIR_TY_PROMISE_BASE
	mod := MirModule(
		funcs: [],
		uses_runtime: true,
		list_elems: [ty_opt_i, ty_res_i],
		map_keys: [MIR_TY_STRING],
		map_vals: [ty_opt_i],
		promise_inners: [MIR_TY_INT],
		result_oks: [MIR_TY_INT],
		result_errs: [MIR_TY_STRING],
	)
	expect_equal(type_layout(mod, ty_opt_i).size, 16)?
	expect_equal(type_layout(mod, ty_res_i).size, 32)?
	expect_equal(type_layout(mod, ty_prom_i).size, 32)?
	expect_equal(ms_cl_load(cl_lib), 0)?

	c := ms_cl_new("", ["opt_level"], ["speed"])
	expect_true(c != 0)?

	dt := emit_static_data(c, mod)
	d_opt := type_desc_data_id(dt, ty_opt_i)
	d_res := type_desc_data_id(dt, ty_res_i)
	d_prom := type_desc_data_id(dt, ty_prom_i)
	expect_true(d_opt != dt.desc_int)?
	expect_true(d_res != dt.desc_int)?
	expect_true(d_prom != dt.desc_int)?
	expect_true(d_opt != d_res)?
	expect_true(d_res != d_prom)?
	ms_cl_free(c)
}

test "MOP_CAST lowers all float conversions cleanly" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	var f = mir_func_new("main", true, 0, [], MIR_TY_INT)
	b0 := f.new_block()
	sp := f.spans[0].clone()
	i8v := f.emit(b0, MOP_ICONST, MIR_TY_INT8, f.add_int(-5), 0, sp.clone())
	u8v := f.emit(b0, MOP_ICONST, MIR_TY_UINT8, f.add_int(7), 0, sp.clone())
	f32_from_i8 := f.emit(b0, MOP_CAST, MIR_TY_FLOAT32, i8v, 0, sp.clone())
	f64_from_f32 := f.emit(b0, MOP_CAST, MIR_TY_FLOAT64, f32_from_i8, 0, sp.clone())
	f64_from_u8 := f.emit(b0, MOP_CAST, MIR_TY_FLOAT64, u8v, 0, sp.clone())
	f32_from_f64 := f.emit(b0, MOP_CAST, MIR_TY_FLOAT32, f64_from_u8, 0, sp.clone())
	_to_i8 := f.emit(b0, MOP_CAST, MIR_TY_INT8, f64_from_f32, 0, sp.clone())
	_to_u64 := f.emit(b0, MOP_CAST, MIR_TY_UINT64, f32_from_f64, 0, sp.clone())
	to_i64 := f.emit(b0, MOP_CAST, MIR_TY_INT, f64_from_f32, 0, sp.clone())
	f.terminate(b0, MOP_RET, to_i64, 0, sp)

	mod := MirModule(funcs: [f], uses_runtime: false)
	obj_res := emit_cranelift_object(cl_lib, mod)
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "interface thunk with narrow var scalar param lowers cleanly" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	// Struct 0: S { v Int32 }, Struct 1: interface Writer { fn write(var out Int32)
	// Void }
	s_ty := MIR_TY_STRUCT_BASE
	w_ty := MIR_TY_STRUCT_BASE + 1

	// Func 0: interface stub Writer__write(self Writer, var out Int32) Void
	var iface_m = mir_func_new(
		"Writer__write",
		false,
		2,
		[w_ty, MIR_TY_INT32],
		MIR_TY_VOID,
	)
	iface_m.param_is_var = [false, true]

	// Func 1: concrete S__write(self S, var out Int32) Void
	var conc_m = mir_func_new("S__write", false, 2, [s_ty, MIR_TY_INT32], MIR_TY_VOID)
	conc_m.param_is_var = [false, true]

	cb0 := conc_m.new_block()
	csp := conc_m.spans[0].clone()
	out_ptr := conc_m.emit(cb0, MOP_LOCAL_ADDR, MIR_TY_INT32, 1, 0, csp.clone())
	val17 := conc_m.emit(
		cb0,
		MOP_ICONST,
		MIR_TY_INT32,
		conc_m.add_int(17),
		0,
		csp.clone(),
	)
	_st := conc_m.emit(cb0, MOP_PTR_STORE, MIR_TY_VOID, out_ptr, val17, csp.clone())
	conc_m.terminate(cb0, MOP_RET, 0, 0, csp)

	// Func 2: main() Int
	var main_f = mir_func_new("main", true, 0, [], MIR_TY_INT)
	x_loc := main_f.add_local(MIR_TY_INT32)
	mb0 := main_f.new_block()
	msp := main_f.spans[0].clone()
	v10 := main_f.emit(
		mb0,
		MOP_ICONST,
		MIR_TY_INT32,
		main_f.add_int(10),
		0,
		msp.clone(),
	)
	_sx := main_f.emit(mb0, MOP_LOCAL_STORE, MIR_TY_VOID, x_loc, v10, msp.clone())
	ex_s := main_f.push_extra(1)
	_e0 := main_f.push_extra(v10)
	s_val := main_f.emit(mb0, MOP_STRUCT_INIT, s_ty, 0, ex_s, msp.clone())
	w_val := main_f.emit(mb0, MOP_IFACE_BOX, w_ty, s_val, 1, msp.clone())
	x_addr := main_f.emit(mb0, MOP_LOCAL_ADDR, MIR_TY_INT32, x_loc, 0, msp.clone())
	ex_c := main_f.push_extra(0)
	_e1 := main_f.push_extra(0)
	_e2 := main_f.push_extra(1)
	_e3 := main_f.push_extra(x_addr)
	_ic := main_f.emit(mb0, MOP_IFACE_CALL, MIR_TY_VOID, w_val, ex_c, msp.clone())
	xr := main_f.emit(mb0, MOP_LOCAL_LOAD, MIR_TY_INT32, x_loc, 0, msp.clone())
	xi := main_f.emit(mb0, MOP_CAST, MIR_TY_INT, xr, 0, msp.clone())
	main_f.terminate(mb0, MOP_RET, xi, 0, msp)

	mod := MirModule(
		funcs: [iface_m, conc_m, main_f],
		structs: [
			MirStruct(name: "S", field_types: [MIR_TY_INT32]),
			MirStruct(
				name: "Writer",
				field_types: [],
				is_iface: true,
				iface_methods: [0],
			),
		],
		uses_runtime: false,
	)
	obj_res := emit_cranelift_object(cl_lib, mod)
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "emits MOP_STR_JOIN and MOP_STR_JOIN_GROW in Cranelift" {
	cl_lib := environment().get_or(Map[String, String]()).get("MS_CRANELIFT") or ""
	if cl_lib.is_empty() { return }

	var f = mir_func_new(
		"str_join_demo",
		false,
		0,
		[MIR_TY_STRING, MIR_TY_INT],
		MIR_TY_STRING,
	)
	bb := f.new_block()
	msp := f.spans[0].clone()
	sp := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_STRING, 0, 0, msp.clone())
	iv := f.emit(bb, MOP_LOCAL_LOAD, MIR_TY_INT, 1, 0, msp.clone())
	si := f.add_string("=")
	sc := f.emit(bb, MOP_SCONST, MIR_TY_STRING, si, 0, msp.clone())
	ex0 := f.push_extra(3)
	_e0 := f.push_extra(sp)
	_e1 := f.push_extra(sc)
	_e2 := f.push_extra(iv)
	j0 := f.emit(bb, MOP_STR_JOIN, MIR_TY_STRING, 0, ex0, msp.clone())
	ex1 := f.push_extra(2)
	_e3 := f.push_extra(j0)
	_e4 := f.push_extra(sc)
	j1 := f.emit(bb, MOP_STR_JOIN_GROW, MIR_TY_STRING, 0, ex1, msp.clone())
	f.terminate(bb, MOP_RET, j1, 0, msp)

	mod := MirModule(funcs: [f], uses_runtime: true)
	obj_res := emit_cranelift_object(cl_lib, mod)
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "emits drop and copy glue for structs, enums, and nullables in Cranelift" {
	cl_lib := environment().get_or(Map[String, String]()).get("MS_CRANELIFT") or ""
	if cl_lib.is_empty() { return }

	rec_ty := MIR_TY_STRUCT_BASE
	en_ty := MIR_TY_ENUM_BASE
	opt_ty := MIR_TY_NULLABLE_BASE + MIR_TY_STRING
	var f = mir_func_new("glue_demo", false, 0, [rec_ty, en_ty, opt_ty], MIR_TY_VOID)
	bb := f.new_block()
	msp := f.spans[0].clone()
	rv := f.emit(bb, MOP_LOCAL_LOAD, rec_ty, 0, 0, msp.clone())
	_rc := f.emit(bb, MOP_VALUE_COPY, rec_ty, rv, 0, msp.clone())
	_d0 := f.emit(bb, MOP_DROP, rec_ty, 0, MIR_NONE, msp.clone())
	_d1 := f.emit(bb, MOP_DROP, en_ty, 1, MIR_NONE, msp.clone())
	_d2 := f.emit(bb, MOP_DROP, opt_ty, 2, MIR_NONE, msp.clone())
	f.terminate(bb, MOP_RET, 0, 0, msp)

	mod := MirModule(
		funcs: [f],
		structs: [
			MirStruct(
				name: "Holder",
				field_types: [MIR_TY_STRING, MIR_TY_INT],
			)
		],
		enums: [
			MirEnum(
				name: "Choice",
				flat_field_types: [MIR_TY_STRING],
				case_flat_offsets: [0, 1],
				case_names: ["Text", "Empty"],
				flat_field_names: ["s"],
			)
		],
		uses_runtime: true,
	)
	obj_res := emit_cranelift_object(cl_lib, mod)
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "emits described externs with raw-record flattening and result_in_place" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	opt_int := MIR_TY_NULLABLE_BASE + MIR_TY_INT
	limits_ty := MIR_TY_STRUCT_BASE
	payload_ty := MIR_TY_STRUCT_BASE + 1
	res_payload := MIR_TY_RESULT_BASE
	res_str := MIR_TY_RESULT_BASE + 1

	// Func 0: extern decode(text String, limits Limits, ignore Bool) Payload!
	var ext_dec = mir_func_new(
		"msstd_test_decode__M0",
		false,
		3,
		[MIR_TY_STRING, limits_ty, MIR_TY_BOOL],
		res_payload,
	)
	ext_dec.is_extern = true

	// Func 1: extern encode(value Payload, pretty Bool) String! (result_in_place)
	var ext_enc = mir_func_new(
		"msstd_test_encode__M0",
		false,
		2,
		[payload_ty, MIR_TY_BOOL],
		res_str,
	)
	ext_enc.is_extern = true

	// Func 2: main() Int calling both described externs
	var main_f = mir_func_new("main", true, 0, [], MIR_TY_INT)
	bb := main_f.new_block()
	sp := main_f.spans[0].clone()
	txt := main_f.emit(
		bb,
		MOP_SCONST,
		MIR_TY_STRING,
		main_f.add_string("{}"),
		0,
		sp.clone(),
	)
	lim_v := main_f.emit(
		bb,
		MOP_ICONST,
		MIR_TY_INT,
		main_f.add_int(1024),
		0,
		sp.clone(),
	)
	n0 := main_f.emit(bb, MOP_NULLABLE_WRAP, opt_int, lim_v, 0, sp.clone())
	n1 := main_f.emit(bb, MOP_NULLABLE_WRAP, opt_int, lim_v, 0, sp.clone())
	n2 := main_f.emit(bb, MOP_NULLABLE_WRAP, opt_int, lim_v, 0, sp.clone())
	ex_lim := main_f.push_extra(3)
	_l0 := main_f.push_extra(n0)
	_l1 := main_f.push_extra(n1)
	_l2 := main_f.push_extra(n2)
	lim := main_f.emit(bb, MOP_STRUCT_INIT, limits_ty, 0, ex_lim, sp.clone())
	ign := main_f.emit(bb, MOP_BCONST, MIR_TY_BOOL, 1, 0, sp.clone())
	ex_dec := main_f.push_extra(3)
	_d0 := main_f.push_extra(txt)
	_d1 := main_f.push_extra(lim)
	_d2 := main_f.push_extra(ign)
	_dec_res := main_f.emit(bb, MOP_CALL, res_payload, 0, ex_dec, sp.clone())
	v1 := main_f.emit(bb, MOP_ICONST, MIR_TY_INT, main_f.add_int(42), 0, sp.clone())
	ex_pay := main_f.push_extra(1)
	_p0 := main_f.push_extra(v1)
	pay := main_f.emit(bb, MOP_STRUCT_INIT, payload_ty, 1, ex_pay, sp.clone())
	ex_enc := main_f.push_extra(2)
	_e0 := main_f.push_extra(pay)
	_e1 := main_f.push_extra(ign)
	_enc_res := main_f.emit(bb, MOP_CALL, res_str, 1, ex_enc, sp.clone())
	zero := main_f.emit(bb, MOP_ICONST, MIR_TY_INT, main_f.add_int(0), 0, sp.clone())
	main_f.terminate(bb, MOP_RET, zero, 0, sp)

	var described = Map[String, List[Int]]()
	described.add(
		"msstd_test_decode",
		[
			NS_SHAPE, NS_STR_IN, NS_HAS_RAW, NS_VALUE, NS_HAS_RAW, NS_VALUE, NS_HAS_RAW,
			NS_VALUE, NS_VALUE, NS_ADDR_MUT, NS_ERR_SLOT
		],
	)
	described.add("msstd_test_encode", [NS_SHAPE, NS_ADDR_IN, NS_VALUE, NS_STR_MUT])

	mod := MirModule(
		funcs: [ext_dec, ext_enc, main_f],
		structs: [
			MirStruct(
				name: "Limits",
				field_names: ["max_bytes", "max_depth", "max_values"],
				field_types: [opt_int, opt_int, opt_int],
			),
			MirStruct(
				name: "Payload",
				field_names: ["id"],
				field_types: [MIR_TY_INT],
			),
		],
		result_oks: [payload_ty, MIR_TY_STRING],
		result_errs: [MIR_TY_STRING, MIR_TY_STRING],
		described_natives: described,
		uses_runtime: true,
	)
	obj_res := emit_cranelift_object(cl_lib, mod)
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "Float32 literals round once directly to binary32 in Cranelift" {
	max_f32 := parse[Float32]("340282356779733661637539395458142568447.0")?
	expect_true(max_f32.is_finite())?
	expect_equal(max_f32.to_float64(), 340282346638528859811704183484516925440.0)?

	max_sci := parse[Float32]("3.4028234663852886e+38")?
	expect_true(max_sci.is_finite())?
	expect_equal(max_sci.to_float64(), 340282346638528859811704183484516925440.0)?

	above_one := parse[Float32]("1.0000000596046448")?
	expect_equal(above_one.to_float64(), 1.0000001192092896)?

	tiny := parse[Float32]("7.0064923216240854e-46")?
	expect_equal(tiny.to_float64(), 1.401298464324817e-45)?

	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	var f = mir_func_new("f32_lits", false, 0, [], MIR_TY_FLOAT32)
	bb := f.new_block()
	sp := f.spans[0].clone()
	s0 := f.add_string("340282356779733661637539395458142568447.0")
	s1 := f.add_string("3.4028234663852886e+38")
	s2 := f.add_string("1.0000000596046448")
	s3 := f.add_string("7.0064923216240854e-46")
	_v0 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s0, 0, sp.clone())
	_v1 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s1, 0, sp.clone())
	_v2 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s2, 0, sp.clone())
	v3 := f.emit(bb, MOP_FCONST, MIR_TY_FLOAT32, s3, 0, sp.clone())
	f.terminate(bb, MOP_RET, v3, 0, sp)

	obj_res := emit_cranelift_object(cl_lib, MirModule(funcs: [f]))
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "inline enum uses 8-byte discriminant layout matching LLVM and MsShape" {
	mod := MirModule(
		funcs: [],
		enums: [
			MirEnum(
				name: "JsonLike",
				flat_field_types: [MIR_TY_BOOL, MIR_TY_STRING],
				case_flat_offsets: [0, 0, 1],
				case_names: ["Null", "Bool", "Str"],
				flat_field_names: ["b", "s"],
			)
		],
	)
	lay := type_layout(mod, MIR_TY_ENUM_BASE)
	expect_equal(lay.align, 8)?
	expect_equal(lay.size, 32)?
	expect_equal(lay.offsets.length(), 3)?
	expect_equal(lay.offsets[0], 0)?
	expect_equal(lay.offsets[1], 8)?
	expect_equal(lay.offsets[2], 16)?
}

test "emit_cl_cgu keeps unaffected per-file object byte-identical across edits and reordering" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	fn build_two_file(swap Bool, b_val Int) MirModule {
		fa_idx := if swap { 1 } else { 0 }
		fb_idx := if swap { 0 } else { 1 }
		files := if swap { ["src/b.ms", "src/a.ms"] } else { ["src/a.ms", "src/b.ms"] }
		var fa = mir_func_new(f"m{fa_idx}__helper", false, 1, [MIR_TY_INT], MIR_TY_INT)
		var spa = fa.spans[0].clone()
		spa.file = fa_idx.to_uint32() or 0
		spa.start = 0
		spa.end = 10
		fa.span = spa.clone()

		abb := fa.new_block()
		p0 := fa.emit(abb, MOP_LOCAL_LOAD, MIR_TY_INT, 0, 0, spa.clone())
		c1 := fa.emit(abb, MOP_ICONST, MIR_TY_INT, fa.add_int(1), 0, spa.clone())
		sum := fa.emit(abb, MOP_ADD_CHK, MIR_TY_INT, p0, c1, spa.clone())
		fa.terminate(abb, MOP_RET, sum, 0, spa.clone())

		var fb = mir_func_new(f"m{fb_idx}__entry_b", false, 0, [], MIR_TY_INT)
		var spb = fb.spans[0].clone()
		spb.file = fb_idx.to_uint32() or 0
		spb.start = 0
		spb.end = 10
		fb.span = spb.clone()

		bbb := fb.new_block()
		bv := fb.emit(bbb, MOP_ICONST, MIR_TY_INT, fb.add_int(b_val), 0, spb.clone())
		ex := fb.push_extra(1)
		_ea := fb.push_extra(bv)
		callee_idx := if swap { 1 } else { 0 }
		res := fb.emit(
			bbb,
			MOP_CALL,
			MIR_TY_INT,
			callee_idx.to_uint32() or 0,
			ex,
			spb.clone(),
		)
		fb.terminate(bbb, MOP_RET, res, 0, spb.clone())

		var fm = mir_func_new("main", false, 0, [], MIR_TY_INT)
		var spm = fm.spans[0].clone()
		spm.file = fb_idx.to_uint32() or 0
		spm.start = 12
		spm.end = 20
		fm.span = spm.clone()

		mbb := fm.new_block()
		mex := fm.push_extra(0)
		b_idx := if swap { 0 } else { 1 }
		mv := fm.emit(
			mbb,
			MOP_CALL,
			MIR_TY_INT,
			b_idx.to_uint32() or 0,
			mex,
			spm.clone(),
		)
		fm.terminate(mbb, MOP_RET, mv, 0, spm.clone())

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
	m2 := build_two_file(true, 99)
	p2 := build_cgu_plan(m2, true)
	common1 := emit_cl_common_cgu(cl_lib, m1, p1)?
	cgu_a1 := emit_cl_cgu(cl_lib, m1, p1, 1, "/tmp", m1.source_files, [])?
	cgu_b1 := emit_cl_cgu(cl_lib, m1, p1, 2, "/tmp", m1.source_files, [])?
	tset1 := emit_cl_tables_set(
		cl_lib,
		[p1.cgus[1].table_symbol.clone(), p1.cgus[2].table_symbol.clone()],
	)?
	cgu_a2 := emit_cl_cgu(cl_lib, m2, p2, 1, "/tmp", m2.source_files, [])?
	expect_true(common1.length() > 100)?
	expect_true(cgu_a1.length() > 100)?
	expect_true(cgu_b1.length() > 100)?
	expect_true(tset1.length() > 64)?
	expect_true(cgu_a1 == cgu_a2)?
}

test "emits block parameters and edge arguments in Cranelift" {
	cl_lib := environment().get_or(Map[String, String]()).get("MS_CRANELIFT") or ""
	if cl_lib.is_empty() { return }

	obj_res := emit_cranelift_object(cl_lib, sum_loop_module())
	expect_true(not obj_res.is_error())?
	expect_true(obj_res.get().length() > 100)?
}

test "emit_cl_object reuses slots across many block-local and cross-block sret temporaries" {
	env := environment().get_or(Map[String, String]())
	cl_lib := (
		env.get("MS_CRANELIFT")
		or ".artifacts/bootstrap/ms/lib/ms/lib/libcranelift.so"
	)
	if cl_lib == "" { return }

	triple_ty := MIR_TY_STRUCT_BASE + 0
	var f = mir_func_new("main", false, 0, [], MIR_TY_INT)
	sp := f.spans[0].clone()
	b0 := f.new_block()
	b1 := f.new_block()
	c1 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(1), 0, sp.clone())
	c2 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(2), 0, sp.clone())
	c3 := f.emit(b0, MOP_ICONST, MIR_TY_INT, f.add_int(3), 0, sp.clone())
	ex_cross := f.push_extra(3)
	_ec0 := f.push_extra(c1)
	_ec1 := f.push_extra(c2)
	_ec2 := f.push_extra(c3)
	cross_val := f.emit(b0, MOP_STRUCT_INIT, triple_ty, 0, ex_cross, sp.clone())
	f.terminate(b0, MOP_JMP, b1, 0, sp.clone())

	var acc = c1

	for i in 0..120 {
		ci := f.emit(b1, MOP_ICONST, MIR_TY_INT, f.add_int(i), 0, sp.clone())
		ex := f.push_extra(3)
		_e0 := f.push_extra(ci)
		_e1 := f.push_extra(c2)
		_e2 := f.push_extra(c3)
		tmp := f.emit(b1, MOP_STRUCT_INIT, triple_ty, 0, ex, sp.clone())
		fld := f.emit(b1, MOP_FIELD_GET, MIR_TY_INT, tmp, 0, sp.clone())
		acc = f.emit(b1, MOP_ADD_CHK, MIR_TY_INT, acc, fld, sp.clone())
	}

	cross_fld := f.emit(b1, MOP_FIELD_GET, MIR_TY_INT, cross_val, 2, sp.clone())
	total := f.emit(b1, MOP_ADD_CHK, MIR_TY_INT, acc, cross_fld, sp.clone())
	f.terminate(b1, MOP_RET, total, 0, sp.clone())

	obj := emit_cranelift_object(
		cl_lib,
		MirModule(
			funcs: [f],
			structs: [
				MirStruct(
					name: "Triple",
					field_types: [
						MIR_TY_INT, MIR_TY_INT, MIR_TY_INT
					],
				)
			],
			uses_runtime: false,
		),
	)?
	expect_true(obj.length() > 64)?
}
