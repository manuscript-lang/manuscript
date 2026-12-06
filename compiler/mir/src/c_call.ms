// How a call to C passes its operands, decided once for both backends.
import (
	MIR_TY_BOOL,
	MIR_TY_INT16,
	MIR_TY_INT8,
	MIR_TY_UINT16,
	MIR_TY_UINT8
) from "./mir.ms"

export C_EXT_NONE Int := 0
export C_EXT_ZERO Int := 1
export C_EXT_SIGN Int := 2

// The extension a C callee expects of a scalar narrower than 32 bits: the caller
// widens it, as clang assumes on x86-64 and Apple arm64 requires.
export fn c_ext(ty UInt32) Int {
	if ty == MIR_TY_BOOL or ty == MIR_TY_UINT8 or ty == MIR_TY_UINT16 { return C_EXT_ZERO }
	if ty == MIR_TY_INT8 or ty == MIR_TY_INT16 { return C_EXT_SIGN }

	return C_EXT_NONE
}
