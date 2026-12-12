import (
	expect_equal, expect_false, expect_true from "@std/test/test.ms",

	bounded_var_bounds, hashable, satisfies, unmet_clone from "./check_bounds.ms",
	data_blocker from "./check_data.ms",
	Checker, ModuleScope, checker_new from "./check_state.ms",
	coerce_expr from "./check_types.ms",
	HK_IFACE_BOX,
	HK_INT_LIT,
	HK_LOCAL_GET,
	HirFunc,
	HirStruct,
	PURITY_TOTAL from "./hir.ms",
	TY_INT, TY_STRING, TY_STRUCT_BASE from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	parse from "@syntax/parser.ms",
	Span from "@syntax/span.ms",
)

fn test_checker() Checker {
	var cx = checker_new()
	if cx.scopes.is_empty() { cx.scopes.append(ModuleScope()) }
	cx.scope_mod = 0
	return cx
}

fn add_method(var cx &Checker, name &String, recv, ret UInt32) UInt32 {
	fid := cx.hir.funcs.length().to_uint32() or 0
	cx.hir.funcs.append(HirFunc(
		id: fid, name: name.clone(), exported: false, is_extern: false,
		purity: PURITY_TOTAL, param_names: ["self"], param_types: [recv], ret_type: ret,
		body: 0, local_names: ["self"], local_types: [recv], local_mut: [false],
		span: Span(0, 0, 0)
	))
	cx.body_nodes.append(AST_NONE)
	cx.body_mod_ids.append(0)
	cx.fn_decl_nodes.append(AST_NONE)
	cx.fn_substs.append(Map[String, UInt32]())
	cx.method_fns[name.clone()] = fid
	return fid
}

test "module-prefixed Data and Hashable bound interfaces satisfy their bounds" {
	var cx = test_checker()
	data_sid := 0.to_uint32() or 0
	data_ty := TY_STRUCT_BASE + data_sid
	cx.hir.structs.append(HirStruct(data_sid, "m1__Data", [], [], is_iface: true))
	cx.iface_types[data_ty] = true
	cx.struct_decl_nodes.append(1)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	hash_sid := 1.to_uint32() or 0
	hash_ty := TY_STRUCT_BASE + hash_sid
	cx.hir.structs.append(HirStruct(hash_sid, "m1__Hashable", [], [], is_iface: true))
	cx.iface_types[hash_ty] = true
	cx.struct_decl_nodes.append(2)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	expect_true(data_blocker(cx, data_ty) == null)?
	expect_true(satisfies(cx, data_ty, "Data"))?
	expect_true(satisfies(cx, data_ty, "Clonable"))?
	expect_true(hashable(cx, hash_ty))?
	expect_true(satisfies(cx, hash_ty, "Hashable"))?
	expect_true(satisfies(cx, hash_ty, "Equal"))?
	expect_true(satisfies(cx, hash_ty, "Clonable"))?
}

test "bounded type variable resolves enclosing function bounds and missing Clonable hint" {
	src := "fn largest[T Comparable](x T) T => x\nfn unique[K Hashable & Clonable](k K) K => k\n"
	ast := parse(0, src)
	var cx = test_checker()
	cx.mod_asts.append(ast.clone())
	expect_equal(ast.decls.length(), 2)?

	decl0 := ast.decls[0]
	decl1 := ast.decls[1]

	// Bounded type variable T for `largest[T Comparable]`.
	t_sid := 0.to_uint32() or 0
	t_ty := TY_STRUCT_BASE + t_sid
	cx.hir.structs.append(
		HirStruct(t_sid, "T", [], [], is_iface: true, unbounded: false)
	)
	cx.iface_types[t_ty] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	fid0 := add_method(cx, "largest", t_ty, t_ty)
	cx.fn_decl_nodes[fid0.to_int().to_uint64_wrapping()] = decl0
	cx.active_fn = fid0.to_int()
	expect_equal(bounded_var_bounds(cx, t_ty), ["Comparable"])?
	expect_true(satisfies(cx, t_ty, "Comparable"))?
	expect_false(satisfies(cx, t_ty, "Clonable"))?
	expect_false(satisfies(cx, t_ty, "Hashable"))?

	hint := unmet_clone(cx, t_ty)
	expect_true(hint != null)?
	if hint != null {
		expect_equal(
			hint,
			"; no bound of T declares it: add `Clonable` to its bounds, as in `[T Comparable & Clonable]`, or call it on a concrete type",
		)?
	}

	// Bounded type variable K for `unique[K Hashable & Clonable]`.
	k_sid := 1.to_uint32() or 0
	k_ty := TY_STRUCT_BASE + k_sid
	cx.hir.structs.append(
		HirStruct(k_sid, "K", [], [], is_iface: true, unbounded: false)
	)
	cx.iface_types[k_ty] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	fid1 := add_method(cx, "unique", k_ty, k_ty)
	cx.fn_decl_nodes[fid1.to_int().to_uint64_wrapping()] = decl1
	cx.active_fn = fid1.to_int()
	expect_true(satisfies(cx, k_ty, "Hashable"))?
	expect_true(satisfies(cx, k_ty, "Equal"))?
	expect_true(satisfies(cx, k_ty, "Clonable"))?
	expect_true(unmet_clone(cx, k_ty) == null)?
}

test "coerce_expr rejects non-implementing values and boxes implementing structs" {
	var cx = test_checker()

	// Interface Shape { fn area() Int }
	shape_sid := 0.to_uint32() or 0
	shape_ty := TY_STRUCT_BASE + shape_sid
	cx.hir.structs.append(HirStruct(shape_sid, "Shape", [], [], is_iface: true))
	cx.iface_types[shape_ty] = true
	cx.struct_decl_nodes.append(1)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])

	area_op := add_method(cx, "Shape__area", shape_ty, TY_INT)
	cx.hir.structs[shape_sid.to_int()].iface_methods.append(area_op)

	// Struct Bad with wrong return type String for area().
	bad_sid := 1.to_uint32() or 0
	bad_ty := TY_STRUCT_BASE + bad_sid
	cx.hir.structs.append(HirStruct(bad_sid, "Bad", [], []))
	cx.struct_decl_nodes.append(2)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	void add_method(cx, "Bad__area", bad_ty, TY_STRING)

	// Struct Good with matching return type Int for area().
	good_sid := 2.to_uint32() or 0
	good_ty := TY_STRUCT_BASE + good_sid
	cx.hir.structs.append(HirStruct(good_sid, "Good", [], []))
	cx.struct_decl_nodes.append(3)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	void add_method(cx, "Good__area", good_ty, TY_INT)

	int_node := cx.hir.add_node(HK_INT_LIT, TY_INT, 1, 0, Span(0, 0, 1))
	bad_node := cx.hir.add_node(HK_LOCAL_GET, bad_ty, 0, 0, Span(0, 0, 1))
	good_node := cx.hir.add_node(HK_LOCAL_GET, good_ty, 1, 0, Span(0, 0, 1))
	expect_equal(coerce_expr(cx, int_node, shape_ty, Span(0, 0, 1)), int_node)?
	expect_equal(coerce_expr(cx, bad_node, shape_ty, Span(0, 0, 1)), bad_node)?

	boxed := coerce_expr(cx, good_node, shape_ty, Span(0, 0, 1))
	expect_equal(cx.hir.tag(boxed), HK_IFACE_BOX)?
	expect_equal(cx.hir.ty(boxed), shape_ty)?
}
