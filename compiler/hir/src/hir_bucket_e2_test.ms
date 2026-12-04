// Unit tests for Bucket E Wave 2 HIR and syntax diagnostics: `!` vs `?` type
// precedence, generic struct bounds, map literal value mismatches, non-function
// local calls, uninferred generic struct constructor arguments, builtin method
// and indirect-call extra positional arguments, bound Map.add, collection add
// argument type mismatches, and value-match Void vs non-Void arm mismatches.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
	HirModule from "./hir.ms",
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

test "type suffix precedence parses Int!String? as optional Result[Int, String]" {
	m := check_src(
		"fn f(value Int!String?) Int {\n\treturn (value or ok(0)).get_or(-1)\n}\nfn g() Int {\n\treturn f(error(7))\n}\n"
	)
	expect_true(
		m.diags.any(
			d => (
				d.code == "MS3001"
				and d.message.contains("expected String, found Int")
			)
		)
	)?
	expect_true(
		not m.diags.any(
			d => d.message.contains("logical operands require Bool")
		)
	)?
}

test "generic struct bounds, map literal mismatches, non-function calls, and uninferred constructors" {
	bound_m := check_src(
		"type Entry[K Hashable, V] {\n\tkey K\n\tvalue V\n}\nfn f(e Entry[List[Int], Int]) Void => void\n"
	)
	expect_true(
		bound_m.diags.any(
			d => (
				d.code == "MS3021"
				and d.message.contains(
					"List[Int] does not satisfy Hashable"
				)
			)
		)
	)?

	map_lit := check_src("fn f() Void {\n\t_m := {\"a\": 1, \"b\": {1: 2}}\n}\n")
	expect_true(
		map_lit.diags.any(
			d => (
				d.code == "MS3001"
				and d.message.contains(
					"expected Int, found Map[Int, Int] (in entry 4 of the literal"
				)
			)
		)
	)?

	not_fn := check_src("fn f() Int {\n\tx := 1\n\treturn x()\n}\n")
	expect_true(
		not_fn.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains(
					"x is not a function (it has type Int)"
				)
			)
		)
	)?

	ctor := check_src(
		"type Box[T] {\n\tvalue T\n}\nfn f() Void {\n\t_b := Box(other: 1)\n}\n"
	)
	expect_true(
		ctor.diags.any(
			d => (
				d.code == "MS3080"
				and d.message.contains(
					"cannot infer constructor type argument T"
				)
			)
		)
	)?
}

test "builtin method arity, indirect call extra args, bound Map.add, collection add types, and value match Void arms" {
	extra := check_src(
		"fn f() Void {\n\t_a := \"a\".replace(\"a\", \"b\", -1)\n\tfirst := \"a\".replace_first\n\t_b := first(\"a\", \"b\", -1)\n}\n"
	)
	extra_hits := extra.diags.filter(
		d => (
			d.code == "MS3000"
			and d.message.contains("too many positional arguments")
		)
	)
	expect_equal(extra_hits.length(), 2)?

	map_add := check_src("fn f(m Map[String, Int]) Void {\n\tm.add(\"a\", true)\n}\n")
	expect_true(
		map_add.diags.any(
			d => (
				d.code == "MS3001"
				and d.message.contains(
					"expected Int, found Bool (in argument 'value' of m.add)"
				)
			)
		)
	)?

	set_add := check_src("fn f(values Set[Int]) Void {\n\tvalues.add(true)\n}\n")
	expect_true(
		set_add.diags.any(
			d => (
				d.code == "MS3001"
				and d.message.contains(
					"expected Int, found Bool (in argument 'value' of values.add)"
				)
			)
		)
	)?

	bound_map_add := check_src(
		"fn f() Int {\n\tvar values = Map[Int, Int]()\n\tadd := values.add\n\treturn add(1, 2).length()\n}\n"
	)
	expect_true(
		bound_map_add.diags.any(
			d => (
				d.code == "MS2001"
				and d.message.contains(
					"unknown or ambiguous member length on Void"
				)
			)
		)
	)?

	val_match := check_src(
		"fn f(var xs List[Int], o Int?) Void {\n\t_r := match o {\n\t\tv => {\n\t\t\txs.set(index: 0, value: v)\n\t\t}\n\t\tnull => {\n\t\t\txs.length()\n\t\t}\n\t}\n}\n"
	)
	expect_true(
		val_match.diags.any(
			d => (
				d.code == "MS3001"
				and d.message.contains("expected Void, found Int")
			)
		)
	)?
}
