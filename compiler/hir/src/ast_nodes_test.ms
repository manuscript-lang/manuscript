// The record of which HIR node each AST node became, which the typed lint rules read.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
	HirModule from "./hir.ms",
	is_nullable_ty from "./types.ms",
	NK_MATCH from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn check_src(src String) HirModule {
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: "main.ms",
				source: src.clone(),
				ast: parse(0, src),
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
	return check_project_hir(graph)
}

test "an f-text interpolation leaves the records of the module's own nodes alone" {
	src := "fn pick(a Int?) Int {\n\tmatch a {\n\t\tx => {\n\t\t\treturn x\n\t\t}\n\t\tnull => {\n\t\t\treturn 0\n\t\t}\n\t}\n}\n\nfn main() Void {\n\tprint(f\"{pick(1)}\")\n}\n"
	hir := check_src(src)
	ast := parse(0, src)
	var scrutinee UInt32 = 0

	for i in 1..ast.tags.length() {
		node := i.to_uint32() or 0
		if ast.tag(node) == NK_MATCH { scrutinee = ast.lhs(node) }
	}

	expect_true(scrutinee != 0)?
	expect_true(is_nullable_ty(hir.type_of_ast(0, scrutinee)))?
}

test "print reports each argument past its optional end text and still checks it" {
	hir := check_src("fn main() Void {\n\tprint(\"a\", \"b\", 2 + 3, 4)\n}\n")
	extra := hir.diags.filter(d => d.message.contains("too many positional arguments"))
	expect_equal(extra.map(d => d.span.start.to_int()), [34, 41])?
}
