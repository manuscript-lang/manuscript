// The runtime functions the compiler replaces with one MIR instruction. Each carries an
// `ms-op` annotation in its header (src/runtime/**), which `native_ops` lists by
// symbol; only the operations with a MIR instruction here are replaced, the rest stay
// calls.
import (
	MOP_BIT_AND,
	MOP_BIT_CLZ,
	MOP_BIT_CTZ,
	MOP_BIT_OR,
	MOP_BIT_POPCNT,
	MOP_BIT_ROTL,
	MOP_BIT_ROTR,
	MOP_BIT_SHL,
	MOP_BIT_SSHR,
	MOP_BIT_USHR,
	MOP_BIT_XOR,
	MOP_FABS,
	MOP_FCEIL,
	MOP_FFLOOR,
	MOP_FSQRT,
	MOP_FTRUNC,
	MOP_WRAP_ADD,
	MOP_WRAP_MUL,
	MOP_WRAP_SUB from "./mir.ms",
	native_ops from "@natives/native_sigs.ms",
)

// The instruction for each runtime symbol that has one.
export fn scalar_op_table() Map[String, UInt8] {
	var by_op = Map[String, UInt8]()
	by_op["and"] = MOP_BIT_AND
	by_op["or"] = MOP_BIT_OR
	by_op["xor"] = MOP_BIT_XOR
	by_op["shl"] = MOP_BIT_SHL
	by_op["sshr"] = MOP_BIT_SSHR
	by_op["ushr"] = MOP_BIT_USHR
	by_op["rotl"] = MOP_BIT_ROTL
	by_op["rotr"] = MOP_BIT_ROTR
	by_op["iadd"] = MOP_WRAP_ADD
	by_op["isub"] = MOP_WRAP_SUB
	by_op["imul"] = MOP_WRAP_MUL
	by_op["popcnt"] = MOP_BIT_POPCNT
	by_op["clz"] = MOP_BIT_CLZ
	by_op["ctz"] = MOP_BIT_CTZ
	by_op["fabs"] = MOP_FABS
	by_op["fsqrt"] = MOP_FSQRT
	by_op["ffloor"] = MOP_FFLOOR
	by_op["fceil"] = MOP_FCEIL
	by_op["ftrunc"] = MOP_FTRUNC

	var out = Map[String, UInt8]()
	for entry in native_ops().entries() {
		if by_op.contains(entry.value) { out[entry.key.clone()] = by_op[entry.value] }
	}
	return out
}

// Whether `op` takes Float64 operands and answers a Float64.
export fn is_float_scalar_op(op UInt8) Bool {
	return op >= MOP_FABS and op <= MOP_FTRUNC
}
