// Unit tests for user `extern type` and `extern fn` native ABI validation.
import (
	expect_equal, expect_true from "@std/test/test.ms",

	check_project_hir from "./check_project.ms",
	HirModule from "./hir.ms",
	Module, ProjectGraph from "@syntax/graph.ms",
	parse from "@syntax/parser.ms",
)

fn check_single(src String) HirModule {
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

test "rejects a generic extern type and accepts a C struct" {
	hir_gen := check_single("extern type Handle[T]\n")
	expect_equal(hir_gen.diags.length(), 1)?
	expect_equal(hir_gen.diags[0].code, "MS3000")?
	expect_equal(
		hir_gen.diags[0].message,
		"extern type Handle cannot be generic; declare one extern type per native handle",
	)?
	expect_equal(hir_gen.diags[0].span.start, 0)?

	hir_fields := check_single("extern type Pair {\n\tsize Int\n}\n")
	expect_equal(hir_fields.diags.length(), 0)?
}

test "rejects reserved msrt_ and msstd_ extern symbols" {
	hir := check_single(
		"extern fn msrt_task_current() Int\nextern fn msstd_exit() Void\n"
	)
	expect_equal(hir.diags.length(), 2)?
	expect_equal(hir.diags[0].code, "MS3000")?
	expect_true(
		hir.diags[0].message.contains(
			"msrt_task_current names a runtime-internal symbol"
		)
	)?
	expect_equal(hir.diags[0].span.start, 0)?
	expect_equal(hir.diags[1].code, "MS3000")?
	expect_true(
		hir.diags[1].message.contains(
			"msstd_exit names a runtime-internal symbol"
		)
	)?
}

test "rejects generic extern fn, defaults, var params, and optional params" {
	hir_gen := check_single("extern fn identity[T](value T) T\n")
	expect_equal(hir_gen.diags.length(), 3)?
	expect_equal(hir_gen.diags[0].code, "MS3000")?
	expect_true(hir_gen.diags[0].message.contains("an extern fn cannot be generic"))?
	expect_true(hir_gen.diags[1].message.contains("extern parameter value has type T"))?
	expect_true(hir_gen.diags[2].message.contains("extern result has type T"))?

	hir_def := check_single("extern fn labs(value Int = 1) Int\n")
	expect_equal(hir_def.diags.length(), 1)?
	expect_equal(
		hir_def.diags[0].message,
		"extern parameter value cannot have a default; the native symbol takes every argument",
	)?

	hir_var := check_single("extern fn bump(var n Int) Void\n")
	expect_equal(hir_var.diags.length(), 1)?
	expect_equal(
		hir_var.diags[0].message,
		"extern parameter n cannot be var; a native borrows its arguments",
	)?

	hir_opt := check_single("extern fn maybe(value Int?) Int\n")
	expect_equal(hir_opt.diags.length(), 1)?
	expect_true(
		hir_opt.diags[0].message.contains(
			"extern parameter value has type Nullable"
		)
	)?
}

test "validates extern signatures, callbacks, and Result error payloads" {
	src := """
		extern type Handle

		enum Wrong {
			Detail(reason String)
		}

		enum Fine {
			Failed(code Int, message String)
		}

		extern fn takes_map(values Map[String, Int]) Void
		extern fn returns_optional() Int?
		extern fn nested_list(values List[List[Int]]) Void
		extern fn wrong_error() Handle!Wrong
		extern fn bad_result_ok() Map[String, Int]!Fine
		extern fn takes_closure(f fn(Map[String, Int]) Int) Void
		extern fn returns_handle(f fn() Handle) Void
		extern fn fine(h Handle, data List[Handle], each fn(Handle, Int8) String) Handle!Fine
	"""
	hir := check_single(src)
	expect_equal(hir.diags.length(), 7)?
	expect_true(hir.diags[0].message.contains("extern parameter values has type Map"))?
	expect_true(hir.diags[1].message.contains("extern result has type Nullable"))?
	expect_true(hir.diags[2].message.contains("extern parameter values has type List"))?
	expect_true(
		hir.diags[3].message.contains(
			"extern error type Wrong must be an alternative"
		)
	)?
	expect_true(hir.diags[4].message.contains("extern Result value has type Map"))?
	expect_true(
		hir.diags[5].message.contains(
			"extern parameter f has type fn(Map[String, Int]) Int"
		)
	)?
	expect_true(
		hir.diags[6].message.contains("extern parameter f has type fn() Handle")
	)?
}

test "a variadic extern call gets its own instance and a bad variadic argument is reported" {
	ok := check_single(
		"extern fn c_printf(fmt Int, ...) Int32 from \"printf\"\nfn f() Void {\n\t_a := c_printf(1, 2, 2.5)\n\t_b := c_printf(1)\n}\n"
	)
	expect_equal(ok.diags.length(), 0)?

	instances := ok.funcs.filter(fn_info => fn_info.variadic_fixed == 1)
	expect_equal(instances.length(), 1)?
	expect_equal(instances[0].param_types.length(), 3)?

	bad := check_single(
		"extern fn c_printf(fmt Int, ...) Int32 from \"printf\"\nfn f() Void {\n\t_a := c_printf(1, \"text\")\n}\n"
	)
	expect_true(bad.diags.any(d => d.message.contains("which C does not pass through")))?
}

test "rejects move, hold, and explicit nullable default on extern fn" {
	hir_move := check_single("extern fn take(move x Int32) Void\n")
	expect_equal(hir_move.diags.length(), 1)?
	expect_true(hir_move.diags[0].message.contains("extern parameter x cannot be move"))?

	hir_hold := check_single("extern fn keep(hold x Int32) Void\n")
	expect_equal(hir_hold.diags.length(), 1)?
	expect_true(hir_hold.diags[0].message.contains("extern parameter x cannot be hold"))?

	hir_def := check_single("extern fn def_opt(x Int? = null) Void\n")
	expect_equal(hir_def.diags.length(), 1)?
	expect_true(
		hir_def.diags[0].message.contains(
			"extern parameter x cannot have a default"
		)
	)?
}
