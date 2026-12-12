// Unit tests for caller_frame()/caller_site() default resolution and generic
// msstd_test_repr lowering.
import (
	expect_contains, expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
	HK_CALL, HK_STR_LIT, HirModule from "./hir.ms",
	TY_INT from "./types.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn has_str_lit_prefix(hir &HirModule, prefix &String) Bool {
	for i in 0..hir.tags.length().to_int_wrapping() {
		if hir.tags[i] == HK_STR_LIT {
			if hir.strings.get(hir.lhs(i.to_uint32() or 0)).starts_with(prefix) {
				return true
			}
		}
	}
	return false
}

fn has_call_to(hir &HirModule, suffix &String) Bool {
	for i in 0..hir.tags.length().to_int_wrapping() {
		if hir.tags[i] != HK_CALL { continue }

		fid := hir.lhs(i.to_uint32() or 0).to_int()
		if (
			fid < hir.funcs.length().to_int_wrapping()
			and hir.funcs[fid].name.ends_with(suffix)
		) {
			return true
		}
	}

	return false
}

test "caller_frame and caller_site defaults resolve by callee module across imports" {
	promise_src := "export fn caller_frame() String {\n\treturn \"\"\n}\n"
	test_src := "import caller_frame from \"@std/concurrency/promise.ms\"\nexport fn caller_site() String {\n\treturn \"\"\n}\nexport fn catch_fault(site String = caller_frame()) String {\n\treturn site\n}\n"
	golden_src := "import caller_site from \"@std/test/test.ms\"\nexport fn expect_golden(site String = caller_site()) String {\n\treturn site\n}\n"
	main_src := "import (\n\tcatch_fault from \"@std/test/test.ms\",\n\texpect_golden from \"@std/test/golden.ms\",\n)\nfn main() Void {\n\t_a := catch_fault()\n\t_b := expect_golden()\n}\n"
	var main_deps = Map[String, UInt32]()
	main_deps["@std/test/test.ms"] = 2
	main_deps["@std/test/golden.ms"] = 3

	var test_deps = Map[String, UInt32]()
	test_deps["@std/concurrency/promise.ms"] = 1

	var golden_deps = Map[String, UInt32]()
	golden_deps["@std/test/test.ms"] = 2

	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0
	path_to_id["concurrency/promise.ms"] = 1
	path_to_id["test/test.ms"] = 2
	path_to_id["test/golden.ms"] = 3

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0, path: "main.ms", source: main_src.clone(),
				ast: parse(0, main_src), deps: [2, 3], spec_to_dep: main_deps,
				is_stdlib: false
			),
			Module(
				id: 1, path: "concurrency/promise.ms", source: promise_src.clone(),
				ast: parse(1, promise_src), deps: [],
				spec_to_dep: Map[String, UInt32](), is_stdlib: true
			),
			Module(
				id: 2, path: "test/test.ms", source: test_src.clone(),
				ast: parse(2, test_src), deps: [1], spec_to_dep: test_deps,
				is_stdlib: true
			),
			Module(
				id: 3, path: "test/golden.ms", source: golden_src.clone(),
				ast: parse(3, golden_src), deps: [2], spec_to_dep: golden_deps,
				is_stdlib: true
			),
		],
		topo_order: [1, 2, 3, 0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 0)?
	expect_true(not has_call_to(hir, "caller_frame"))?
	expect_true(not has_call_to(hir, "caller_site"))?
	expect_true(has_str_lit_prefix(hir, "main.ms:6 in "))?
	expect_true(has_str_lit_prefix(hir, "main.ms:7:"))?
}

test "user-defined caller_site function is not hijacked" {
	src := "fn caller_site() Int {\n\treturn 5\n}\nfn site(value Int = caller_site()) Int {\n\treturn value\n}\nfn main() Int {\n\treturn site() + caller_site()\n}\n"
	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0

	graph := ProjectGraph(
		modules: [Module(
			id: 0, path: "main.ms", source: src.clone(), ast: parse(0, src), deps: [],
			spec_to_dep: Map[String, UInt32](), is_stdlib: false
		)],
		topo_order: [0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 0)?

	var caller_site_calls = 0

	for i in 0..hir.tags.length().to_int_wrapping() {
		if hir.tags[i] != HK_CALL { continue }

		fid := hir.lhs(i.to_uint32() or 0).to_int()

		if (
			fid < hir.funcs.length().to_int_wrapping()
			and hir.funcs[fid].name.ends_with("caller_site")
		) {
			expect_equal(hir.tys[i], TY_INT)?
			caller_site_calls += 1
		}
	}

	expect_equal(caller_site_calls, 2)?
}

test "msstd_test_repr lowers as generic extern call even on resource types" {
	internal_src := "export extern fn msstd_test_repr[T](value T) String\n"
	test_src := "import msstd_test_repr from \"@std/internal/test/test.ms\"\nexport fn repr[T](value T) String {\n\treturn msstd_test_repr(value)\n}\n"
	main_src := "import repr from \"@std/test/test.ms\"\ntype Token {\n\tid Int\n}\nfn move Token.close() Void {\n\treturn\n}\nfn main() String {\n\tt := Token(1)\n\treturn repr(t)\n}\n"
	var main_deps = Map[String, UInt32]()
	main_deps["@std/test/test.ms"] = 2

	var test_deps = Map[String, UInt32]()
	test_deps["@std/internal/test/test.ms"] = 1

	var path_to_id = Map[String, UInt32]()
	path_to_id["main.ms"] = 0
	path_to_id["internal/test/test.ms"] = 1
	path_to_id["test/test.ms"] = 2

	graph := ProjectGraph(
		modules: [
			Module(
				id: 0, path: "main.ms", source: main_src.clone(),
				ast: parse(0, main_src), deps: [2], spec_to_dep: main_deps,
				is_stdlib: false
			),
			Module(
				id: 1, path: "internal/test/test.ms", source: internal_src.clone(),
				ast: parse(1, internal_src), deps: [],
				spec_to_dep: Map[String, UInt32](), is_stdlib: true
			),
			Module(
				id: 2, path: "test/test.ms", source: test_src.clone(),
				ast: parse(2, test_src), deps: [1], spec_to_dep: test_deps,
				is_stdlib: true
			),
		],
		topo_order: [1, 2, 0],
		path_to_id: path_to_id,
		diags: [],
		stdlib_root: "",
	)
	hir := check_project_hir(graph)
	expect_equal(hir.diags.length(), 0)?

	var extern_repr_calls = 0

	for i in 0..hir.tags.length().to_int_wrapping() {
		if hir.tags[i] != HK_CALL { continue }

		fid := hir.lhs(i.to_uint32() or 0).to_int()

		if fid < hir.funcs.length().to_int_wrapping() {
			f := hir.funcs[fid]

			if f.is_extern and f.name.starts_with("msstd_test_repr") {
				extern_repr_calls += 1
				expect_contains(f.name, "msstd_test_repr")?
			}
		}
	}

	expect_equal(extern_repr_calls, 1)?
}
