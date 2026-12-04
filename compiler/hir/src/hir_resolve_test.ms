import (
	expect_equal, expect_true from "@std/test/test.ms",

	Checker, ModuleScope, checker_new from "./check_state.ms",
	HirFunc, HirStruct, PURITY_TOTAL from "./hir.ms",
	member_names, report_unknown_member from "./member_hint.ms",
	report_unknown_binding, report_unknown_type from "./resolve_diag.ms",
	TY_ERROR, TY_STRING, TY_STRUCT_BASE from "./types.ms",
	AST_NONE from "@syntax/ast.ms",
	Span from "@syntax/span.ms",
)

fn test_checker() Checker {
	var cx = checker_new()
	if cx.scopes.is_empty() { cx.scopes.append(ModuleScope()) }
	cx.scope_mod = 0
	return cx
}

fn add_iface(
	var cx Checker,
	name,
	method_name String,
	in_scope Bool,
	decl_node UInt32,
) UInt32 {
	sid := cx.hir.structs.length().to_uint32() or 0
	fid := cx.hir.funcs.length().to_uint32() or 0
	cx.hir.funcs.append(
		HirFunc(
			id: fid,
			name: f"{name}__{method_name}",
			exported: false,
			is_extern: false,
			purity: PURITY_TOTAL,
			param_names: ["self"],
			param_types: [TY_STRUCT_BASE + sid],
			ret_type: TY_STRING,
			body: 0,
			local_names: ["self"],
			local_types: [TY_STRUCT_BASE + sid],
			local_mut: [false],
			span: Span(0, 0, 0),
		)
	)
	cx.hir.structs.append(
		HirStruct(
			sid,
			name.clone(),
			[],
			[],
			is_iface: true,
			iface_methods: [fid],
		)
	)
	cx.iface_types[TY_STRUCT_BASE + sid] = true
	cx.struct_decl_nodes.append(decl_node)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	if in_scope { cx.scopes[0].structs[name.clone()] = sid }
	return TY_STRUCT_BASE + sid
}

fn add_free_type_var(var cx Checker, name String) UInt32 {
	sid := cx.hir.structs.length().to_uint32() or 0
	cx.hir.structs.append(
		HirStruct(sid, name.clone(), [], [], is_iface: true, unbounded: true)
	)
	cx.iface_types[TY_STRUCT_BASE + sid] = true
	cx.struct_decl_nodes.append(AST_NONE)
	cx.struct_mod_ids.append(0)
	cx.struct_method_decls.append([])
	return TY_STRUCT_BASE + sid
}

test "fixture outside test with make_fixture reports MS2001 fixture scope message" {
	var cx = test_checker()
	report_unknown_binding(cx, Span(0, 77, 84), "fixture")
	expect_equal(cx.hir.diags.length(), 1)?
	expect_equal(cx.hir.diags[0].code, "MS2001")?
	expect_equal(cx.hir.diags[0].span.start, 77)?
	expect_equal(
		cx.hir.diags[0].message,
		"fixture is available only in tests with a local make_fixture factory; declare fn make_fixture() returning a concrete TestHooks implementer in this file",
	)?
}

test "unknown binding pass suggests writing void" {
	var cx = test_checker()
	report_unknown_binding(cx, Span(0, 0, 4), "pass")
	expect_equal(cx.hir.diags.length(), 1)?
	expect_equal(cx.hir.diags[0].code, "MS2001")?
	expect_equal(
		cx.hir.diags[0].message,
		"unknown binding pass; 'pass' is not a keyword, so write 'void' for an empty block or match arm",
	)?
}

test "report_unknown_type suggests nearby type alias in module scope" {
	var cx = test_checker()
	cx.scopes[0].aliases["UserId"] = 0
	report_unknown_type(cx, Span(0, 0, 6), "Userld")
	expect_equal(cx.hir.diags.length(), 1)?
	expect_equal(cx.hir.diags[0].code, "MS2001")?
	expect_equal(cx.hir.diags[0].message, "unknown type Userld; did you mean 'UserId'?")?
}

test "free type variable skips interface shadowed by its own name" {
	var cx = test_checker()
	void add_iface(cx, "Named", "name", true, 1)

	tvar := add_free_type_var(cx, "Named")
	report_unknown_member(cx, Span(0, 10, 14), tvar, "name")
	expect_equal(cx.hir.diags.length(), 1)?
	expect_equal(cx.hir.diags[0].code, "MS2001")?
	expect_equal(
		cx.hir.diags[0].message,
		"unknown or ambiguous member name on Named; Named has no bound, so it has no operations: bound it where it is declared, as in `fn f[Named Contract]` for a function or `fn var Repository[Named Contract].add` for a method of a generic type",
	)?
}

test "free type variable suggests declaring interface when not shadowed" {
	var cx = test_checker()
	void add_iface(cx, "Named", "name", true, 1)

	tvar := add_free_type_var(cx, "T")
	report_unknown_member(cx, Span(0, 10, 14), tvar, "name")
	expect_equal(cx.hir.diags.length(), 1)?
	expect_equal(cx.hir.diags[0].code, "MS2001")?
	expect_equal(
		cx.hir.diags[0].message,
		"unknown or ambiguous member name on T; T has no bound, so it has no operations: bound it where it is declared, as in `fn f[T Named]` for a function or `fn var Repository[T Named].add` for a method of a generic type",
	)?
}

test "free type variable ignores out-of-scope interface" {
	var cx = test_checker()
	void add_iface(cx, "Hidden", "label", false, 1)

	tvar := add_free_type_var(cx, "T")
	report_unknown_member(cx, Span(0, 10, 15), tvar, "label")
	expect_equal(cx.hir.diags.length(), 1)?
	expect_true(cx.hir.diags[0].message.contains("`fn f[T Contract]`"))?
}

test "member_names includes interface method names" {
	var cx = test_checker()
	iface := add_iface(cx, "Shape", "area", true, 1)
	names := member_names(cx, iface)
	expect_true(names.contains("area"))?
}

test "report_unknown_member suppresses cascading error on error types" {
	var cx = test_checker()
	report_unknown_member(cx, Span(0, 0, 3), TY_ERROR, "foo")
	report_unknown_member(cx, Span(0, 0, 3), cx.intern_list_ty(TY_ERROR), "foo")
	expect_equal(cx.hir.diags.length(), 0)?
}
