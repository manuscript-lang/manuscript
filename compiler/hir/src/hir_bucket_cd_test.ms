// Unit tests for Bucket C/D HIR diagnostics: generic inference
// shape/conflict/open/missing, invalid self-bounds, prelude interface hints, nested
// Self in interface ops, generic diag deduplication, and diagnostic/fix span precision.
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

test "generic inference reports shape mismatch, conflict, open error callback, and missing arg" {
	shape := check_src(
		"fn count[T](items List[T], extra Int) Int => extra\nfn f() Int => count(1, 2)\n"
	)
	expect_equal(shape.diags.length(), 1)?
	expect_equal(shape.diags[0].code, "MS3001")?
	expect_true(shape.diags[0].message.contains("the argument must be a List[T]"))?

	missing := check_src(
		"fn map_all[T, U](xs List[T], f fn(T) U) List[U] { return [] }\nfn f() Void { void map_all([1, 2]) }\n"
	)
	expect_equal(missing.diags.length(), 1)?
	expect_equal(missing.diags[0].code, "MS3003")?
	expect_true(missing.diags[0].message.contains("missing argument f: fn(Int) _"))?

	conflict := check_src(
		"fn f[T](second T, first T?) Void => return\nfn g() Void => f(first: 4, second: \"x\")\n"
	)
	expect_true(
		conflict.diags.any(
			d => (
				d.code == "MS3080"
				and d.message.contains("conflicting generic inference")
			)
		)
	)?
	expect_true(
		conflict.diags.any(
			d => d.code == "MS3001" and d.message.contains(
				"expected Int, found String"
			)
		)
	)?

	open_cb := check_src(
		"fn run[T](op fn() T!) Bool => op().is_error()\nfn g() Void { void run(() => error(Error(\"x\"))) }\n"
	)
	expect_equal(open_cb.diags.length(), 1)?
	expect_equal(open_cb.diags[0].code, "MS3080")?
	expect_true(
		open_cb.diags[0].message.contains(
			"cannot infer type argument T for run"
		)
	)?
}

test "invalid self-bound, prelude interface hint, bounded var hint, and nested Self in interface" {
	self_bound := check_src(
		"interface Named { fn name() String }\ntype Box[Named Named] { cause Named }\nfn Box[Named].name() String => self.cause.name()\n"
	)
	expect_true(
		self_bound.diags.any(
			d => (
				d.code == "MS3000"
				and d.message.contains("resolves to a type parameter")
			)
		)
	)?
	expect_true(
		self_bound.diags.any(
			d => d.code == "MS2001" and d.message.contains(
				"Named has no bound"
			)
		)
	)?

	clonable := check_src("fn copy[T](x T) T { return x.clone() }\n")
	expect_equal(clonable.diags.length(), 1)?
	expect_true(clonable.diags[0].message.contains("fn f[T Clonable]"))?

	bounded := check_src(
		"fn size[T Equal](v T) Int { return v.length() }\nfn main() Void { void size(1) }\n"
	)
	expect_equal(bounded.diags.length(), 1)?
	expect_true(bounded.diags[0].message.contains("no bound of T declares it"))?

	nested_self := check_src("interface Copier { fn copies() List[Self] }\n")
	expect_equal(nested_self.diags.length(), 1)?
	expect_equal(nested_self.diags[0].code, "MS3000")?
	expect_true(
		nested_self.diags[0].message.contains(
			"Self can only be a whole parameter or result type"
		)
	)?
}

test "method-without-parens fix spans full receiver and bare fat-arrow return points at return" {
	fix_hir := check_src("fn f() Int { return [1, 2].length }\n")
	expect_equal(fix_hir.diags.length(), 1)?
	expect_equal(fix_hir.diags[0].fix_span.start.to_int(), 20)?
	expect_equal(fix_hir.diags[0].fix_span.end.to_int(), 33)?

	bare := check_src("fn call() Int => return\n")
	expect_equal(bare.diags.length(), 1)?
	expect_equal(bare.diags[0].span.start.to_int(), 17)?
}
