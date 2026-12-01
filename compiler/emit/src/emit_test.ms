import (
	expect_true from "@std/test/test.ms",

	emit_llvm_ir from "./emit_llvm.ms",
	MOP_ADD_CHK, MOP_ICONST, MOP_RET, MirModule, mir_func_new from "@mir/mir.ms",
	span_none from "@syntax/span.ms",
)

test "emits valid LLVM IR with checked arithmetic and C main wrapper" {
	var f = mir_func_new("main", false, 0, [], 3)
	bb := f.new_block()
	c1 := f.add_int(20)
	c2 := f.add_int(22)
	v1 := f.emit(bb, MOP_ICONST, 3, c1, 0, span_none())
	v2 := f.emit(bb, MOP_ICONST, 3, c2, 0, span_none())
	sum := f.emit(bb, MOP_ADD_CHK, 3, v1, v2, span_none())
	f.terminate(bb, MOP_RET, sum, 0, span_none())

	ir := emit_llvm_ir(MirModule([f]))
	expect_true(ir.contains("define i64 @ms_fn_main"))?
	expect_true(ir.contains("@llvm.sadd.with.overflow.i64"))?
	expect_true(ir.contains("define i32 @main"))?
}
