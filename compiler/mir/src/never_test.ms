import (
	expect_equal from "@std/test/test.ms",

	MIR_TY_INT, MIR_TY_VOID, mir_func_new, mir_ty_of from "./mir.ms",
	TY_NEVER from "@hir/types.ms",
	span_none from "@syntax/span.ms",
)

// `msrt_panic` is declared with a `Never` result by the standard library and with a
// `Void` one by the checker's own calls. A back end that declares a native once from
// its first call must see one signature, not two.
test "a result that never returns is Void in MIR" {
	expect_equal(mir_ty_of(TY_NEVER), MIR_TY_VOID)?
	expect_equal(mir_ty_of(MIR_TY_INT), MIR_TY_INT)?

	var f = mir_func_new("stop", false, 0, [], TY_NEVER)
	expect_equal(f.ret_type, MIR_TY_VOID)?

	blk := f.new_block()
	call := f.emit(blk, 20, TY_NEVER, 0, 0, span_none())
	expect_equal(f.tys[call.to_int()], MIR_TY_VOID)?
}
