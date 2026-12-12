import (
	Bytes from "@std/bytes.ms",
	CMemory, c_memory from "@std/c.ms",
	sin from "@std/math/math.ms",
)

extern fn cos(x Float) Float

fn pure_math() Float {
	return sin(1.0)
}

fn direct_internal_ffi() Float {
	return cos(1.0)
}

fn raw_copy(m &CMemory[UInt8]) Bytes {
	return m.to_bytes()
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
