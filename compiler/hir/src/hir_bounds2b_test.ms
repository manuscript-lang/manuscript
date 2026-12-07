import (
	expect_equal, expect_true from "@std/test/test.ms",

	data_blocker, data_message from "./check_data.ms",
	specialise_unused_generics from "./check_generic.ms",
	interface_hint, shape_gap from "./check_mismatch.ms",
	Checker, ModuleScope, checker_new from "./check_state.ms",
	HirFunc, HirStruct, PURITY_TOTAL from "./hir.ms",
	order_diagnostics from "./order.ms",
	TY_INT, TY_STRING, TY_STRUCT_BASE, TY_VOID from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	Diagnostic, Span from "@syntax/span.ms",
)

fn test_checker() Checker {
	var cx = checker_new()
	if cx.scopes.is_empty() { cx.scopes.append(ModuleScope()) }
	cx.scope_mod = 0
	return cx
}

fn add_method(var cx Checker, name String, recv, ret UInt32) UInt32 {
	fid := cx.hir.funcs.length().to_uint32() or 0
	cx.hir.funcs.append(
		HirFunc(
			id: fid,
			name: name.clone(),
			exported: false,
			is_extern: false,
			purity: PURITY_TOTAL,
			param_names: ["self"],
			param_types: [recv],
			ret_type: ret,
			body: 0,
			local_names: ["self"],
			local_types: [recv],
			local_mut: [false],
			span: Span(0, 0, 0),
		)
	)
	cx.method_fns[name.clone()] = fid
	return fid
}

test "order_diagnostics keeps MS3040 in final-stage emission order" {
	var ds = [
		Diagnostic("type", Span(0, 95, 100), "cycle B.a", code: "MS3040"),
		Diagnostic("type", Span(0, 40, 45), "body err", code: "MS3001"),
		Diagnostic("type", Span(0, 66, 70), "cycle A.b", code: "MS3040"),
	]
	bodies := [0.to_uint32() or 0, 30.to_uint32() or 0, 60.to_uint32() or 0]
	order_diagnostics(ds, bodies)
	expect_equal(ds.length(), 3)?
	expect_equal(ds[0].message, "body err")?
	expect_equal(ds[1].message, "cycle B.a")?
	expect_equal(ds[2].message, "cycle A.b")?
}

test "order_diagnostics preserves MS3040 reverse-offset multi-cycle order" {
	var ds = [
		Diagnostic(
			"type",
			Span(0, 245, 250),
			"recursive generic applications must preserve their parameters in A.b",
			code: "MS3040",
		),
		Diagnostic(
			"type",
			Span(0, 216, 221),
			"recursive generic applications must preserve their parameters in B.a",
			code: "MS3040",
		),
	]
	order_diagnostics(ds)
	expect_equal(ds.length(), 2)?
	expect_true(ds[0].message.contains("A.b"))?
	expect_true(ds[1].message.contains("B.a"))?
}

test "data_blocker checks opaque before closeable and recurses into fields" {
	var cx = test_checker()

	// Struct 0: opaque FileHandle with a close() method.
	fh_sid := 0.to_uint32() or 0
	fh_ty := TY_STRUCT_BASE + fh_sid
	cx.hir.structs.append(HirStruct(fh_sid, "FileHandle", [], [], is_opaque: true))
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	void add_method(cx, "FileHandle__close", fh_ty, TY_VOID)

	// Struct 1: Report holding field `log FileHandle`.
	rep_sid := 1.to_uint32() or 0
	rep_ty := TY_STRUCT_BASE + rep_sid
	cx.hir.structs.append(HirStruct(rep_sid, "Report", ["log"], [fh_ty]))
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	why := data_blocker(cx, rep_ty)
	expect_true(why != null)?

	if why != null {
		msg := data_message(cx, rep_ty, why)
		expect_equal(
			msg,
			"Report does not satisfy Data; field log is FileHandle, opaque; return a plain value from the module that declares it",
		)?
	}
}

test "data_blocker rejects interface value and accepts Data bound" {
	var cx = test_checker()
	shape_sid := 0.to_uint32() or 0
	shape_ty := TY_STRUCT_BASE + shape_sid
	cx.hir.structs.append(HirStruct(shape_sid, "Shape", [], [], is_iface: true))
	cx.iface_types[shape_ty] = true
	cx.struct_decl_nodes.append(1)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	why_iface := data_blocker(cx, shape_ty)
	expect_true(why_iface != null)?
	if why_iface != null {
		expect_equal(
			data_message(cx, shape_ty, why_iface),
			"Shape does not satisfy Data; it is an interface value; send the plain data behind it",
		)?
	}

	tv_sid := 1.to_uint32() or 0
	tv_ty := TY_STRUCT_BASE + tv_sid
	cx.hir.structs.append(HirStruct(tv_sid, "T", [], [], is_iface: true, is_data: true))
	cx.iface_types[tv_ty] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	expect_true(data_blocker(cx, tv_ty) == null)?
}

test "specialise_unused_generics checks generic fn even when already instantiated" {
	var cx = test_checker()
	ast := parse(0, "fn show[T](value T) Int => 1\n")
	decl := ast.decls[0]
	cx.mod_asts.append(ast)

	fid := add_method(cx, "show", TY_INT, TY_INT)
	cx.fn_decl_nodes.append(decl)
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_substs.append(Map[String, UInt32]())

	// Pretend show(1) already instantiated show with Int.
	cx.mono_funcs[f"{fid}__{TY_INT}"] = fid

	created := specialise_unused_generics(cx, 0)
	expect_equal(created.length(), 1)?

	inst_subst := cx.fn_substs[created[0].to_int()]
	tv_ty := inst_subst.get("T")
	expect_true(tv_ty != null)?
	if tv_ty != null { expect_true(cx.is_free_type_variable(tv_ty))? }
}

test "interface_hint reports shape_gap and concrete value advice" {
	var cx = test_checker()

	// Interface Shape { fn area() Int }
	shape_sid := 0.to_uint32() or 0
	shape_ty := TY_STRUCT_BASE + shape_sid
	area_op := add_method(cx, "Shape__area", shape_ty, TY_INT)
	cx.hir.structs.append(
		HirStruct(
			shape_sid,
			"Shape",
			[],
			[],
			is_iface: true,
			iface_methods: [area_op],
		)
	)
	cx.iface_types[shape_ty] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	// Unbounded type variable T
	tv_sid := 1.to_uint32() or 0
	tv_ty := TY_STRUCT_BASE + tv_sid
	cx.hir.structs.append(
		HirStruct(tv_sid, "T", [], [], is_iface: true, unbounded: true)
	)
	cx.iface_types[tv_ty] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	expect_equal(
		interface_hint(cx, tv_ty, shape_ty),
		"; use a concrete value implementing Shape",
	)?

	// Source concrete struct Box missing area()
	box_sid := 2.to_uint32() or 0
	box_ty := TY_STRUCT_BASE + box_sid
	cx.hir.structs.append(HirStruct(box_sid, "Box", [], []))
	cx.struct_decl_nodes.append(1)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	expect_equal(shape_gap(cx, box_ty, shape_ty) or "", "area is missing")?
	expect_equal(
		interface_hint(cx, box_ty, shape_ty),
		"; Box does not satisfy Shape by its own methods (area is missing); declare each operation as a method of Box with the interface's exact signature",
	)?

	// Source concrete struct Bad with wrong return type on area()
	bad_sid := 3.to_uint32() or 0
	bad_ty := TY_STRUCT_BASE + bad_sid
	cx.hir.structs.append(HirStruct(bad_sid, "Bad", [], []))
	cx.struct_decl_nodes.append(2)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	void add_method(cx, "Bad__area", bad_ty, TY_STRING)
	expect_equal(
		shape_gap(cx, bad_ty, shape_ty) or "",
		"area must be declared as fn area() Int",
	)?
	expect_equal(
		interface_hint(cx, bad_ty, shape_ty),
		"; Bad does not satisfy Shape by its own methods (area must be declared as fn area() Int); declare each operation as a method of Bad with the interface's exact signature",
	)?
}
