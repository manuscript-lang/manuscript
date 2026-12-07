// Unit tests for test module `make_fixture` / `TestHooks` / `run_fixture_file[F]`.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir, check_project_hir_tests from "./check_project.ms",
	HK_CALL, HK_CLOSURE, HK_FN_VALUE, HirModule from "./hir.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

TEST_RUNNER_STUB String := "export fn run_test_files(files List[fn(List[Int], String) Void]) Int {\n\treturn 0\n}\nexport fn run_plain_file(file Int, tests List[fn() Void!], indices, selected List[Int], results String) Void {\n\treturn\n}\nexport fn run_fixture_file[F](file Int, make fn() F, before_all, before_each fn(var F) Void!, move after_each, after_all fn(var F) Void!, tests List[fn(var F) Void!], indices, selected List[Int], results String) Void {\n\tvar state = make()\n\tvoid before_all(state)\n\tvoid before_each(state)\n\tfor t in tests {\n\t\tvoid t(state)\n\t}\n\tvoid after_each(state)\n\tvoid after_all(state)\n}\n"

fn check_test_graph(src String, include_tests Bool) HirModule {
	runner_path := "@std/internal/test_runner.ms"
	graph := ProjectGraph(
		modules: [
			Module(
				id: 0,
				path: runner_path.clone(),
				source: TEST_RUNNER_STUB.clone(),
				ast: parse(0, TEST_RUNNER_STUB),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: true,
			),
			Module(
				id: 1,
				path: "fixture_test.ms",
				source: src.clone(),
				ast: parse(1, src),
				deps: [],
				spec_to_dep: Map[String, UInt32](),
				is_stdlib: false,
			),
		],
		topo_order: [0, 1],
		path_to_id: Map[String, UInt32](),
		diags: [],
		stdlib_root: "",
	)
	if include_tests { return check_project_hir_tests(graph) }

	return check_project_hir(graph)
}

test "binds var fixture and synthesizes run_fixture_file call with hooks and no-ops" {
	src := "type Counter {\n\tvalue Int\n}\nfn make_fixture() Counter {\n\treturn Counter(0)\n}\nfn var Counter.before_each() Void! {\n\tself.value = 1\n}\nfn var Counter.after_each() Void! {\n\tself.value = 10\n}\ntest \"increments\" {\n\tfixture.value += 1\n}\ntest \"reads\" {\n\t_v := fixture.value\n}\n"
	hir := check_test_graph(src, true)
	expect_equal(hir.diags.length(), 0)?

	// Both test functions bind `var fixture Counter`.
	var test_count = 0

	for f in hir.funcs {
		if not f.name.starts_with("__ms_test_") { continue }

		test_count += 1
		expect_equal(f.param_names.length(), 1)?
		expect_equal(f.param_names[0], "fixture")?
		expect_equal(f.param_is_var.length(), 1)?
		expect_true(f.param_is_var[0])?
	}

	expect_equal(test_count, 2)?

	// `run_fixture_file[Counter]` is monomorphized and checked, and omitted hooks get no-op closures.
	has_run_fixture_inst := hir.funcs.any(
		f => f.name.contains("run_fixture_file__M") and f.body != 0
	)
	expect_true(has_run_fixture_inst)?
	expect_true(hir.funcs.any(f => f.name == "__ms_noop_before_all_0"))?
	expect_true(hir.funcs.any(f => f.name == "__ms_noop_after_all_0"))?
	expect_true(not hir.funcs.any(f => f.name == "__ms_noop_before_each_0"))?
	expect_true(not hir.funcs.any(f => f.name == "__ms_noop_after_each_0"))?

	// The synthesized file runner calls `run_fixture_file__M*` with 10 arguments.
	var found_fixture_call = false

	for n in 1..hir.tags.length() {
		if hir.tags[n] != HK_CALL { continue }

		callee := hir.funcs[hir.a[n].to_int()].name.clone()
		if not callee.contains(
			"run_fixture_file__M"
		) { continue }

		found_fixture_call = true

		ex := hir.b[n].to_int()
		expect_equal(hir.extra[ex], 10)?

		// Arg 1: make_fixture (`HK_FN_VALUE`), Arg 2: before_all no-op (`HK_CLOSURE`),
		// Arg 3: before_each method (`HK_FN_VALUE`), Arg 4: after_each method
		// (`HK_FN_VALUE`), Arg 5: after_all no-op (`HK_CLOSURE`).
		expect_equal(hir.tags[hir.extra[ex + 2].to_int()], HK_FN_VALUE)?
		expect_equal(hir.tags[hir.extra[ex + 3].to_int()], HK_CLOSURE)?
		expect_equal(hir.tags[hir.extra[ex + 4].to_int()], HK_FN_VALUE)?
		expect_equal(hir.tags[hir.extra[ex + 5].to_int()], HK_FN_VALUE)?
		expect_equal(hir.tags[hir.extra[ex + 6].to_int()], HK_CLOSURE)?
	}

	expect_true(found_fixture_call)?
}

test "default no-op hooks when fixture declares no lifecycle methods" {
	src := "type State {\n\tvalue Int\n}\nfn make_fixture() State {\n\treturn State(7)\n}\ntest \"one\" {\n\t_v := fixture.value\n}\n"
	hir := check_test_graph(src, true)
	expect_equal(hir.diags.length(), 0)?
	expect_true(hir.funcs.any(f => f.name == "__ms_noop_before_all_0"))?
	expect_true(hir.funcs.any(f => f.name == "__ms_noop_before_each_0"))?
	expect_true(hir.funcs.any(f => f.name == "__ms_noop_after_each_0"))?
	expect_true(hir.funcs.any(f => f.name == "__ms_noop_after_all_0"))?
}

test "validates make_fixture signature and TestHooks contract" {
	hir_arg := check_test_graph(
		"type Counter {\n\tv Int\n}\nfn make_fixture(x Int) Counter {\n\treturn Counter(x)\n}\ntest \"t\" {\n\treturn\n}\n",
		false,
	)
	expect_equal(hir_arg.diags.length(), 1)?
	expect_equal(hir_arg.diags[0].code, "MS3000")?
	expect_true(hir_arg.diags[0].message.contains("nongeneric zero-argument function"))?

	hir_gen := check_test_graph(
		"type Counter {\n\tv Int\n}\nfn make_fixture[T]() Counter {\n\treturn Counter(0)\n}\ntest \"t\" {\n\treturn\n}\n",
		false,
	)
	expect_equal(hir_gen.diags.length(), 1)?
	expect_equal(hir_gen.diags[0].code, "MS3000")?
	expect_true(hir_gen.diags[0].message.contains("nongeneric zero-argument function"))?

	hir_iface := check_test_graph(
		"interface FakeHooks {\n\tvar fn before_all() Void!\n}\nfn make_fixture() FakeHooks {\n\tpanic(\"x\")\n}\ntest \"t\" {\n\treturn\n}\n",
		false,
	)
	expect_true(
		hir_iface.diags.any(
			d => d.code == "MS3000" and d.message.contains(
				"concrete type implementing"
			)
		)
	)?

	hir_bad_hook := check_test_graph(
		"type Counter {\n\tv Int\n}\nfn make_fixture() Counter {\n\treturn Counter(0)\n}\nfn Counter.before_each() Void! {\n\treturn\n}\ntest \"t\" {\n\treturn\n}\n",
		false,
	)
	expect_equal(hir_bad_hook.diags.length(), 1)?
	expect_equal(hir_bad_hook.diags[0].code, "MS3000")?
	expect_true(hir_bad_hook.diags[0].message.contains("concrete type implementing"))?

	// Non-test module with make_fixture(x Int) is not rejected.
	hir_non_test := check_test_graph(
		"fn make_fixture(x Int) Int {\n\treturn x\n}\n",
		false,
	)
	expect_equal(hir_non_test.diags.length(), 0)?
}
