// Targeted regression tests for B08: Decimal literals in rejected constants,
// constant member-access rejection with unknown-binding walking, and Map index
// `or` fallback hints.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_ast from "./check.ms",
	check_constants from "./check_constants.ms",
	check_const_type_unknowns, check_decimal_imports from "./check_lit.ms",
	checker_new from "./check_state.ms",
	NK_CONST_DECL from "@syntax/ast.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn b08_graph_for(source String) ProjectGraph {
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

test "decimal literal inside rejected constant does not emit MS2002" {
	src := """
		price := discount(price: 20d, percent: 10d).get(0d)
		_ignored := discount(price: 20d, percent: 10d)
	"""
	graph := b08_graph_for(src)
	var cx = checker_new()
	check_constants(cx, graph.modules[0].ast)
	check_decimal_imports(cx, graph)

	codes := cx.hir.diags.map(d => d.code.clone())
	expect_equal(codes, ["MS3070", "MS3070"])?
}

test "decimal literal in valid constant without import still emits MS2002" {
	src := "price := 20d\n"
	graph := b08_graph_for(src)
	var cx = checker_new()
	check_constants(cx, graph.modules[0].ast)
	check_decimal_imports(cx, graph)

	has_ms2002 := cx.hir.diags.any(
		d => d.code == "MS2002" and d.message.starts_with(
			"Decimal literal requires"
		)
	)
	expect_true(has_ms2002)?
}

test "constant member access on unknown name reports MS3070 and MS2001" {
	src := """
		add := values.add
		size := add(1, 2).length()
	"""
	graph := b08_graph_for(src)
	mod := graph.modules[0]
	var cx = checker_new()
	check_constants(cx, mod.ast)

	for decl in mod.ast.decls {
		if mod.ast.tag(
			decl
		) != NK_CONST_DECL or mod.ast.lhs(
			decl
		) == 0 { continue }

		value := mod.ast.extra[mod.ast.rhs(decl).to_int() + 2]
		check_const_type_unknowns(cx, mod, value)
	}

	ms3070_count := cx.hir.diags.filter(d => d.code == "MS3070").length()
	has_ms2001_values := cx.hir.diags.any(
		d => d.code == "MS2001" and d.message.starts_with(
			"unknown binding values"
		)
	)
	expect_equal(ms3070_count, 2)?
	expect_true(has_ms2001_values)?
}

test "constant member access on local enum type remains allowed" {
	src := """
		enum Color {
			Red
			Blue
		}
		primary := Color.Red
	"""
	hir := check_ast(parse(0, src))
	expect_equal(hir.diags.map(d => d.message.clone()), [])?
}

test "map index or default emits map get_or fallback hint" {
	src := """
		fn main() Void {
			counts := {"a": 1}
			print(counts["b"] or 0)
			xs := [1, 2]
			print(xs[5] or 0)
		}
	"""
	hir := check_ast(parse(0, src))
	msgs := hir.diags.map(d => d.message.clone())
	expect_equal(msgs.length(), 2)?
	expect_true(msgs[0].contains("`m[key]` faults on a missing key"))?
	expect_true(msgs[1].contains("`xs[i]` faults out of range"))?
}
