import (
	expect_contains, expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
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

fn graph_with_deps(main_src, dep_a_src, dep_b_src String) ProjectGraph {
	var spec_to_dep = Map[String, UInt32]()
	spec_to_dep["./a.ms"] = 1
	spec_to_dep["./b.ms"] = 2

	main_mod := Module(
		id: 0,
		path: "main.ms",
		source: main_src.clone(),
		ast: parse(0, main_src),
		deps: [1, 2],
		spec_to_dep: spec_to_dep,
		is_stdlib: false,
	)
	dep_a := Module(
		id: 1,
		path: "a.ms",
		source: dep_a_src.clone(),
		ast: parse(1, dep_a_src),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: false,
	)
	dep_b := Module(
		id: 2,
		path: "b.ms",
		source: dep_b_src.clone(),
		ast: parse(2, dep_b_src),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: false,
	)
	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0
	path_to_id["a.ms"] = 1
	path_to_id["b.ms"] = 2
	return ProjectGraph(
		modules: [main_mod, dep_a, dep_b],
		topo_order: [1, 2, 0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
}

test "public record, fn, and alias exposing private types report MS3000" {
	rec_src := "type PrivateId {\n\tvalue String\n}\n\nexport type PublicRecord {\n\tids List[PrivateId]\n}\n"
	rec_hir := check_project_hir(graph_for(rec_src))
	expect_equal(rec_hir.diags.length(), 1)?
	expect_equal(rec_hir.diags[0].code, "MS3000")?
	expect_contains(
		rec_hir.diags[0].message,
		"public signature exposes private type PrivateId; add 'export' to its declaration or keep the function private",
	)?

	fn_src := "type PrivateToken {\n\tvalue String\n}\n\nexport fn issue() PrivateToken {\n\treturn PrivateToken(\"token\")\n}\n"
	fn_hir := check_project_hir(graph_for(fn_src))
	expect_equal(fn_hir.diags.length(), 1)?
	expect_equal(fn_hir.diags[0].code, "MS3000")?
	expect_contains(
		fn_hir.diags[0].message,
		"public signature exposes private type PrivateToken",
	)?

	alias_src := "type Row {\n\tid Int\n}\n\nexport type Rows = List[Row]\n"
	alias_hir := check_project_hir(graph_for(alias_src))
	expect_equal(alias_hir.diags.length(), 1)?
	expect_equal(alias_hir.diags[0].code, "MS3000")?
	expect_contains(
		alias_hir.diags[0].message,
		"public signature exposes private type Row",
	)?
}

test "private alias to builtin and shadowed type param are allowed in public signatures" {
	ok_src := "type Count = Int\ntype T {\n\tv Int\n}\n\nexport fn total(c Count) Count => c\nexport fn id[T](x T) T => x\n"
	ok_hir := check_project_hir(graph_for(ok_src))
	expect_equal(ok_hir.diags.length(), 0)?
}

test "colliding renamed imports report MS2002 at the local alias" {
	main_src := "import (\n\talpha as clash from \"./a.ms\",\n\tbeta as clash from \"./b.ms\",\n)\n\nexport fn main() Int => 0\n"
	dep_a := "export fn alpha() Int => 1\n"
	dep_b := "export fn beta() Int => 2\n"
	hir := check_project_hir(graph_with_deps(main_src, dep_a, dep_b))
	expect_equal(hir.diags.length(), 1)?
	expect_equal(hir.diags[0].code, "MS2002")?
	expect_equal(
		hir.diags[0].message,
		"import clash collides with another clash in this module; rename one with 'import beta as other_name from ...'",
	)?
	expect_true(not hir.diags[0].has_end)?
}
