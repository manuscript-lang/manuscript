import (
	Bytes from "@std/bytes.ms",
	ConstPtr, c_memory from "@std/c.ms",
	sin from "@std/math/math.ms",

	msrt_bytes_from_ptr from "@std/internal/c/bytes.ms",
	sin as libm_sin from "@std/internal/c/libm.ms",
)

fn pure_math() Float {
	return sin(1.0)
}

fn direct_internal_ffi() Float {
	return libm_sin(1.0)
}

fn raw_copy(p ConstPtr[UInt8]) Bytes {
	return msrt_bytes_from_ptr(p, 4)
}

fn helper_mem() Void {
	void c_memory[UInt8](16)
}

fn main() Void {
	void pure_math()
	void direct_internal_ffi()
	helper_mem()
	void raw_copy
	void c_memory[UInt8](16)
}
