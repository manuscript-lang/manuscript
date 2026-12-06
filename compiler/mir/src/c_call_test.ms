import (
	expect_equal from "@std/test/test.ms",

	C_EXT_NONE, C_EXT_SIGN, C_EXT_ZERO, c_ext from "./c_call.ms",
	MIR_TY_BOOL,
	MIR_TY_INT,
	MIR_TY_INT16,
	MIR_TY_INT32,
	MIR_TY_INT8,
	MIR_TY_UINT16,
	MIR_TY_UINT8 from "./mir.ms",
)

test "a C callee gets narrow integers and Bool widened by the caller" {
	expect_equal(c_ext(MIR_TY_INT8), C_EXT_SIGN)?
	expect_equal(c_ext(MIR_TY_INT16), C_EXT_SIGN)?
	expect_equal(c_ext(MIR_TY_UINT8), C_EXT_ZERO)?
	expect_equal(c_ext(MIR_TY_UINT16), C_EXT_ZERO)?
	expect_equal(c_ext(MIR_TY_BOOL), C_EXT_ZERO)?
	expect_equal(c_ext(MIR_TY_INT32), C_EXT_NONE)?
	expect_equal(c_ext(MIR_TY_INT), C_EXT_NONE)?
}
