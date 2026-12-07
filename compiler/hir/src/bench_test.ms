// Unit tests for the bench entry: `bench` blocks run through the bench driver, `test`
// blocks stay out of a bench build, and a bench body's last value reaches the sink.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir_bench, check_project_hir_tests from "./check_project.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

TEST_RUNNER_STUB String := "export fn run_test_files(files List[fn(List[Int], String) Void]) Int {\n\treturn 0\n}\nexport fn run_plain_file(file Int, tests List[fn() Void!], indices, selected List[Int], results String) Void {\n\treturn\n}\nexport fn run_fixture_file[F](file Int, make fn() F, before_all, before_each fn(var F) Void!, move after_each, after_all fn(var F) Void!, tests List[fn(var F) Void!], indices, selected List[Int], results String) Void {\n\tvar state = make()\n\tvoid before_all(state)\n\tfor t in tests {\n\t\tvoid t(state)\n\t}\n}\n"
BENCH_STUB String := "export fn keep[T](value T) Void {\n\treturn\n}\nexport fn run_bench_block(body fn() Void!, operations Int) Void! {\n\treturn body()\n}\nexport fn run_bench_fixture[F](body fn(var F) Void!, operations Int, var state F) Void! {\n\treturn body(state)\n}\n"

fn module(id UInt32, path, source String, stdlib Bool) Module {
	return Module(
		id: id,
		path: path.clone(),
		source: source.clone(),
		ast: parse(id, source),
		deps: [],
		spec_to_dep: Map[String, UInt32](),
		is_stdlib: stdlib,
	)
}

fn graph_of(src String) ProjectGraph {
	return ProjectGraph(
		modules: [
			module(
				0,
				"@std/internal/test_runner.ms",
				TEST_RUNNER_STUB,
				true,
			),
			module(1, "@std/test/bench.ms", BENCH_STUB, true),
			module(2, "sample_bench.ms", src, false),
		],
		topo_order: [0, 1, 2],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
}

SAMPLE String := "test \"adds\" {\n\tx := 1 + 1\n\tvoid x\n}\nbench \"sums\" per 4 {\n\tvar total = 0\n\ttotal += 1\n\ttotal\n}\nbench \"calls\" {\n\tvoid 1\n}\n"

test "a bench build lists the bench blocks and times each with the driver" {
	hir := check_project_hir_bench(graph_of(SAMPLE))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.test_names, ["sample_bench.ms::sums", "sample_bench.ms::calls"])?
	expect_equal(hir.funcs.filter(f => f.name.starts_with("__ms_bench_")).length(), 2)?
	expect_true(hir.funcs.any(f => f.name.ends_with("run_bench_block") and f.body != 0))?
}

test "a test build lists the test blocks only" {
	hir := check_project_hir_tests(graph_of(SAMPLE))
	expect_equal(hir.diags.length(), 0)?
	expect_equal(hir.test_names, ["sample_bench.ms::adds"])?
	expect_equal(hir.funcs.filter(f => f.name.starts_with("__ms_bench_")).length(), 0)?
}

test "the last value of a bench body goes to the sink, instantiated for its type" {
	hir := check_project_hir_bench(graph_of(SAMPLE))

	// The declaration, and the instance for `Int`, the type of the one value kept.
	expect_equal(hir.funcs.filter(f => f.name.contains("keep")).length(), 2)?
}

test "a bench body that is checked reports its errors in a test build too" {
	src := "bench \"bad\" {\n\ty Int := \"no\"\n\tvoid y\n}\n"
	expect_true(check_project_hir_bench(graph_of(src)).diags.length() > 0)?
	expect_true(check_project_hir_tests(graph_of(src)).diags.length() > 0)?
}

test "a bench of a fixture file is timed with the fixture driver" {
	src := "type Counter {\n\tvalue Int\n}\nfn make_fixture() Counter {\n\treturn Counter(0)\n}\nbench \"reads\" {\n\tfixture.value\n}\n"
	hir := check_project_hir_bench(graph_of(src))
	expect_equal(hir.diags.length(), 0)?
	expect_true(
		hir.funcs.any(
			f => (f.name.contains("run_bench_fixture__M") and f.body != 0)
		)
	)?
	expect_equal(hir.funcs.filter(f => f.name.starts_with("__ms_bench_")).length(), 1)?
}
