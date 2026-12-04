import (
	expect_equal from "@std/test/test.ms",

	display_fn_name, name_closures from "./display.ms",
	MIR_TY_INT, MOP_CLOSURE, MOP_RET, MirFunc, mir_func_new from "./mir.ms",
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
