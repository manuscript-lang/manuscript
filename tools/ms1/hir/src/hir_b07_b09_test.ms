// Unit tests for declaration limits, generic parameter rules, receiver checks, type-set
// value rejections, prelude shadowing, overlapping impls, and plain-string hints.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	register_project_funcs from "./check_project_funcs.ms",
	register_project_structs from "./check_project_structs.ms",
	ConstDeclRef, checker_new from "./check_state.ms",
	HirModule from "./hir.ms",
	TY_INT from "./types.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
	Span from "@syntax/span.ms",
)

fn check_decls(src String) HirModule {
	ast := parse(0, src)
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
				source: src.clone(),
				ast: ast.clone(),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			)
		],
		topo_order: [0],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	var cx = checker_new()
	cx.mod_asts = [ast]
	cx.sources = [src.clone()]

	var mod_structs = [Map[String, UInt32]()]
	var mod_enums = [Map[String, UInt32]()]
	var mod_consts = [Map[String, Int]()]
	var mod_const_types = [Map[String, UInt32]()]
	var mod_const_exprs = [Map[String, ConstDeclRef]()]
	var mod_fns = [Map[String, UInt32]()]
	register_project_structs(
		cx,
		graph,
		mod_structs,
		mod_enums,
		mod_consts,
		mod_const_types,
		mod_const_exprs,
	)
	register_project_funcs(cx, graph, mod_structs, mod_enums, mod_fns)
	return cx.hir
}

fn line_starts(src String) List[UInt32] {
	var starts = List[UInt32]()
	starts.append(0)

	bytes := src.view_bytes()
	for i in 0..bytes.length() {
		if bytes.get(i) == 10 {
			starts.append((i + 1).to_uint32() or 0)
		}
	}
	return starts
}

test "rejects function with more than 32 parameters" {
	params := (0..33).map(i => f"a{i} Int")
	src := f"fn f({params.join(", ")}) Int => a0\n"
	hir := check_decls(src)
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_equal(
		hir.diags[0].message,
		"a function takes at most 32 parameters; pass a record instead",
	)?
}

test "rejects function and method with more than 16 type parameters" {
	tps := (0..17).map(i => f"T{i}")
	tlist := tps.join(", ")
	hir_fn := check_decls(f"fn f[{tlist}](x T0) Int => 1\n")
	expect_true(
		hir_fn
		.diags
		.any(
			d => (
				d.code == "MS3000"
				and d.message == "a function takes at most 16 type parameters; group related ones into a record type"
			)
		)
	)?

	hir_m := check_decls(
		f"type B[{tlist}] \{\n\ta T0\n\}\nfn B[{tlist}].get() Int => 1\n"
	)
	expect_true(
		hir_m
		.diags
		.any(
			d => (
				d.code == "MS3000"
				and d.message == "a method takes at most 16 type parameters, its receiver's included; group related ones into a record type"
			)
		)
	)?
}

test "rejects non-defaulted type parameter after a defaulted one" {
	hir := check_decls("fn f[A = Int, B](value B) B => value\n")
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_equal(
		hir.diags[0].message,
		"type parameter B needs a default because an earlier parameter has one; give B a default or move it before the defaulted parameters",
	)?
}

test "rejects method receiver missing type arguments" {
	hir := check_decls("type B[T] {\n\tx T\n}\nfn B.f() Int => 1\n")
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_equal(
		hir.diags[0].message,
		"a method of B names one receiver argument per type parameter, as in 'fn B[T].name()'",
	)?
}

test "rejects type set used as a value type" {
	hir := check_decls("type Number = Int | Float\nfn f(x Number) Int => 0\n")
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_equal(
		hir.diags[0].message,
		"Number is a type set, which constrains a type parameter and has no values; write fn f[T Number](...) or use one of its members",
	)?
}

test "prelude-reusing type reports MS3012 once for methods" {
	src := "type List[T] { ... }\nfn List[T].map[U](x T) Int { ... }\nfn List[T].length() Int { ... }\n"
	hir := check_decls(src)
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS3012")?
}

test "reports MS3010 for overlapping generic method implementations" {
	hir_box := check_decls(
		"type Box[T] {\n\tvalue T\n}\nfn Box[T].get() T => self.value\nfn Box[Int].get() Int => self.value\n"
	)
	expect_true(
		hir_box
		.diags
		.any(
			d => (
				d.code == "MS3010"
				and d.message == "duplicate or overlapping implementation of get on Box: another receiver form of the same type could match the same application"
			)
		)
	)?

	hir_disjoint := check_decls(
		"type Box[T] {\n\tvalue T\n}\nfn Box[Int].get() Int => self.value\nfn Box[String].get() String => self.value\n"
	)
	expect_true(not hir_disjoint.diags.any(d => d.code == "MS3010"))?
}

test "unread local binding hints when plain string writes {name}" {
	src := "fn main() Void {\n\ttotal := 3\n\tprint(\"total: {total}\")\n}\n"
	ast := parse(0, src)
	var cx = checker_new()
	cx.mod_asts = [ast]
	cx.sources = [src.clone()]
	cx.hir.source_line_starts = [line_starts(src)]

	lid := cx.declare_local("total", TY_INT, false)
	cx.track_binding(lid, Span(0, 18, 28))
	cx.report_unread_bindings([false])
	expect_equal(cx.hir.diags.length(), 1)?
	expect_equal(cx.hir.diags[0].code, "MS3000")?
	expect_equal(
		cx.hir.diags[0].message,
		"local binding total is never read: the string on line 3 writes {total} as text, but only an f\"...\" string interpolates",
	)?
}
