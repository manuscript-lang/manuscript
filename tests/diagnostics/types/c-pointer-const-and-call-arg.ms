// conform: tags=testing,tier-core
// conform: phase=check
import (
	Bytes from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr, const_pointer_to, list_ptr, pointer_to from "@std/c.ms",
)

fn check_const(p ConstPtr[Int32]) Void {
	p.write(1)
}

export fn main() Int {
	var x Int32 = 1
	b := Bytes([1, 2])
	var xs List[UInt8] = [1, 2]
	p1 := pointer_to(x)
	p2 := const_pointer_to(x)
	p3 := bytes_ptr(b)
	p4 := list_ptr(xs)
	void p1
	void p2
	void p3
	void p4
	return 0
}
// expect-error: MS2001 9:7 unknown or ambiguous member write on ConstPtr[Int32]; available: address, copy, equals, offset_bytes, read, to_mut, to_string
// expect-error: MS3000 16:11 `pointer_to` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps
// expect-error: MS3000 17:11 `const_pointer_to` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps
// expect-error: MS3000 18:11 `bytes_ptr` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps
// expect-error: MS3000 19:11 `list_ptr` may only appear as a direct argument to an `extern fn` call; use CMemory for memory C keeps
