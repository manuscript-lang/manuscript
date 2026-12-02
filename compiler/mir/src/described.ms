// How a call to a generic native (`msrt_promise_put[T]`) is shaped, shared by the back
// ends: the native's parameter kinds say which operands pass by address and where the
// type descriptors go, which the written operands do not carry.
import (
	MIR_TY_NULLABLE_BASE, MIR_TY_RESULT_BASE, MirModule, mir_result_ok from "./mir.ms",
	NS_ADDR_MUT, NS_ERR_SLOT from "@natives/native_sigs.ms",
)

// The runtime function a generic extern instance (`msrt_promise_put__M3`) stands for.
export fn native_symbol(name String) String {
	parts := name.split("__M")
	return parts[0].clone()
}

// The native's parameter kinds when it takes a type descriptor of a generic value
// (`msrt_promise_put[T]`), else none: such a call passes the value's address and the
// descriptor, which the written operands do not carry.
export fn described_kinds(module MirModule, name String) List[Int] {
	kinds := module.described_natives.get(native_symbol(name)) or []
	return kinds.clone()
}

// How many of `kinds` take a written operand or descriptor: the out slot and error slot
// of a `T?` or `T!` result come after them.
export fn described_count(kinds List[Int], ret UInt32) Int {
	var n = kinds.length()
	if ret < MIR_TY_NULLABLE_BASE or n == 0 { return n }

	if kinds[n - 1] == NS_ERR_SLOT { n -= 1 }
	if n > 0 and kinds[n - 1] == NS_ADDR_MUT { n -= 1 }
	return n
}

// The type a generic native's descriptor stands for: the last value passed by address,
// else the payload of its optional or result.
export fn described_type(
	module MirModule,
	has_addressed Bool,
	addressed,
	ret UInt32,
) UInt32 {
	if has_addressed { return addressed }
	if ret >= MIR_TY_RESULT_BASE { return mir_result_ok(module, ret) }
	if ret >= MIR_TY_NULLABLE_BASE { return ret - MIR_TY_NULLABLE_BASE }

	return ret
}
