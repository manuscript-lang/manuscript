import (
	expect_equal from "@std/test/test.ms",

	display_fn_name, is_trace_hidden_adapter, name_closures from "./display.ms",
	MIR_TY_INT, MOP_CLOSURE, MOP_RET, MirFunc, mir_func_new from "./mir.ms",
	display_source_file from "@abi/source_path.ms",
	span_none from "@syntax/span.ms",
)

// A function `name` that builds the closure function `inner` (or none when -1).
fn builder(name String, inner Int) MirFunc {
	var f = mir_func_new(name.clone(), false, 0, [], MIR_TY_INT)
	b := f.new_block()
	var made UInt32 = 0
	if inner >= 0 {
		made = f.emit(
			b,
			MOP_CLOSURE,
			MIR_TY_INT,
			inner.to_uint32() or 0,
			0,
			span_none(),
		)
	}
	f.terminate(b, MOP_RET, made, 0, span_none())
	return f
}

test "a closure nested deeper than any pass count is named by its whole chain" {
	// `outer` builds __lam_8, which builds __lam_7, and so on to __lam_1; the table lists
	// the innermost first, so each pass can name only one level.
	var funcs = [builder("outer", 8), builder("__lam_1", -1)]
	for i in 2..9 {
		funcs.append(builder(f"__lam_{i}", i - 1))
	}
	name_closures(funcs)

	var want = display_fn_name("outer")

	for i in 0..8 {
		want = f"{want}.closure"
		expect_equal(funcs[8 - i].display, want)?
	}
}

test "display_fn_name strips generic instance marks of any arity and on receivers" {
	expect_equal(display_fn_name("extract__M0"), "extract")?
	expect_equal(display_fn_name("m3__extract__M0"), "extract")?
	expect_equal(display_fn_name("pair__M0_1"), "pair")?
	expect_equal(display_fn_name("triple__M0_1_2"), "triple")?
	expect_equal(display_fn_name("map__M0"), "map")?
	expect_equal(display_fn_name("Result__M0_1__get"), "Result.get")?
	expect_equal(display_fn_name("m1__Result__M0_1__map__M2"), "Result.map")?
	expect_equal(display_fn_name("m2__Map__M0_0__filter"), "Map.filter")?
	expect_equal(display_fn_name("m2__Set__M0__map__M1"), "Set.map")?
	expect_equal(display_fn_name("m2__Set__M0__map__M1.body"), "Set.map")?
	expect_equal(display_fn_name("m2__Set__M0__map__M1.spec0"), "Set.map")?

	// Non-instance segments and a top-level name starting with M are preserved.
	expect_equal(display_fn_name("M0"), "M0")?
	expect_equal(display_fn_name("Foo__M"), "Foo.M")?
	expect_equal(display_fn_name("Foo__M1a"), "Foo.M1a")?
}

test "display_source_file flattens stdlib core prelude paths and keeps subdirectories" {
	expect_equal(display_source_file("/repo/src/stdlib/core/core.ms"), "@std/core.ms")?
	expect_equal(
		display_source_file("/repo/src/stdlib/core/string.ms"),
		"@std/string.ms",
	)?
	expect_equal(
		display_source_file("C:\\repo\\src\\stdlib\\core\\core.ms"),
		"@std/core.ms",
	)?
	expect_equal(display_source_file("@std/core/core.ms"), "@std/core.ms")?
	expect_equal(display_source_file("@std/core.ms"), "@std/core.ms")?
	expect_equal(
		display_source_file("/repo/src/stdlib/collections/collections.ms"),
		"@std/collections/collections.ms",
	)?
	expect_equal(
		display_source_file("/repo/src/stdlib/math/math.ms"),
		"@std/math/math.ms",
	)?
	expect_equal(display_source_file("/tmp/user/main.ms"), "main.ms")?
}

test "display_source_file does not treat user or test stdlib directories as @std" {
	expect_equal(
		display_source_file("tests/lang/stdlib/task-stack-overflow.ms"),
		"task-stack-overflow.ms",
	)?
	expect_equal(display_source_file("/repo/tests/lang/stdlib/foo.ms"), "foo.ms")?
	expect_equal(display_source_file("C:\\repo\\tests\\lang\\stdlib\\foo.ms"), "foo.ms")?
	expect_equal(display_source_file("src/stdlib/core/core.ms"), "@std/core.ms")?
	expect_equal(
		display_source_file("/usr/local/lib/ms/stdlib/core/core.ms"),
		"@std/core.ms",
	)?
	expect_equal(
		display_source_file(
			"/usr/local/lib/ms/stdlib/collections/collections.ms"
		),
		"@std/collections/collections.ms",
	)?
}

test "is_trace_hidden_adapter matches __fnref_ and __bm_ adapters only" {
	expect_equal(is_trace_hidden_adapter("__fnref_m0__crash"), true)?
	expect_equal(is_trace_hidden_adapter("__bm_977"), true)?
	expect_equal(is_trace_hidden_adapter("__lam_1"), false)?
	expect_equal(is_trace_hidden_adapter("m0__Item__run"), false)?
	expect_equal(is_trace_hidden_adapter("main"), false)?
}

test "display_fn_name drops the counter of a compiler-made function" {
	expect_equal(display_fn_name("__lam_5901"), ".lam")?
	expect_equal(display_fn_name("__lam_5902"), ".lam")?
	expect_equal(display_fn_name("__icopy_126"), ".icopy")?
	expect_equal(display_fn_name("__default_169_4"), ".default")?
	expect_equal(display_fn_name("__lam_5.body"), ".lam")?
	expect_equal(display_fn_name("__lam_5.spec3"), ".lam")?
}
