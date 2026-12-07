import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir, check_project_hir_tests from "./check_project.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn graph_for(source String) ProjectGraph {
	mod := Module(
		id: 0,
		path: "main.ms",
		source: source.clone(),
		ast: parse(0, source),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: false,
	)
	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0
	return ProjectGraph(
		modules: [mod],
		topo_order: [0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
}

fn graph_with_decimal(source String) ProjectGraph {
	dec_src := "export type Decimal {\n\tw0 Int\n\tw1 Int\n\tw2 Int\n}\n"
	var spec_to_dep = Map[String, UInt32]()
	spec_to_dep["@std/math/decimal.ms"] = 1

	main_mod := Module(
		id: 0,
		path: "main.ms",
		source: source.clone(),
		ast: parse(0, source),
		deps: [1],
		spec_to_dep: spec_to_dep,
		is_stdlib: false,
	)
	dec_mod := Module(
		id: 1,
		path: "math/decimal.ms",
		source: dec_src.clone(),
		ast: parse(1, dec_src),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: true,
	)
	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0
	path_to_id["math/decimal.ms"] = 1
	return ProjectGraph(
		modules: [main_mod, dec_mod],
		topo_order: [1, 0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
}

test "decimal literal without canonical import reports MS2002 once with fix" {
	src := "price := 100d\npercent := 15d\ndiscounted := price * (1d - percent / 100d)\n"
	hir := check_project_hir(graph_for(src))
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS2002")?
	expect_equal(
		hir.diags[0].message,
		"Decimal literal requires the canonical Decimal import; add: import Decimal from \"@std/math/decimal.ms\"",
	)?
	expect_true(hir.diags[0].has_fix)?
	expect_equal(
		hir.diags[0].fix_replacement,
		"import Decimal from \"@std/math/decimal.ms\"\n",
	)?
}

test "decimal literal in test body without import reports MS2002 and suppresses unread warning" {
	src := "test \"dec\" {\n\tfinite := 1d / 3d\n}\n"
	hir := check_project_hir_tests(graph_for(src))
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS2002")?
}

test "decimal literal with canonical Decimal import is accepted" {
	src := "import Decimal from \"@std/math/decimal.ms\"\nprice := 12.50d\n"
	hir := check_project_hir(graph_with_decimal(src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "rejected constant still reports unknown type in nested lambda signature" {
	src := "values := [0]\n_server := network().serve(\n\taddress: \"127.0.0.1:0\",\n\thandler: fn(request) HttpResponse {\n\t\tvalues.append(1)\n\t\treturn panic(\"no\")\n\t}\n)\n"
	hir := check_project_hir(graph_for(src))
	expect_equal(hir.diags.length(), 2)?
	expect_equal(hir.diags[0].code, "MS3070")?
	expect_equal(hir.diags[1].code, "MS2001")?
	expect_true(hir.diags[1].message.starts_with("unknown type HttpResponse"))?
}

test "constant enum case member access is accepted" {
	src := "enum Color {\n\tRed\n\tBlue\n}\nPRIMARY := Color.Red\n"
	hir := check_project_hir(graph_for(src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

fn graph_with_const_alias() ProjectGraph {
	dep_src := "export BASE Int := 7919\nexport ALIAS Int := BASE\n"
	main_src := "import ALIAS from \"./dep.ms\"\nfn f(x Int) Bool {\n\treturn x == ALIAS\n}\n"
	var spec_to_dep = Map[String, UInt32]()
	spec_to_dep["./dep.ms"] = 1

	main_mod := Module(
		id: 0,
		path: "main.ms",
		source: main_src.clone(),
		ast: parse(0, main_src),
		deps: [1],
		spec_to_dep: spec_to_dep,
		is_stdlib: false,
	)
	dep_mod := Module(
		id: 1,
		path: "dep.ms",
		source: dep_src.clone(),
		ast: parse(1, dep_src),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: false,
	)
	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0
	path_to_id["dep.ms"] = 1
	return ProjectGraph(
		modules: [main_mod, dep_mod],
		topo_order: [1, 0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
}

test "imported constant defined by another constant resolves its names in its own module" {
	hir := check_project_hir(graph_with_const_alias())
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
	expect_equal(hir.ints.filter(v => v == 7919).length(), 3)?
}
