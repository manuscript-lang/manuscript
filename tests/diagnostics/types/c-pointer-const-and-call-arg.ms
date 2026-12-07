// conform: tags=testing,tier-core
// conform: phase=check
import (
	Bytes from "@std/bytes.ms",
	ConstPtr, Ptr, bytes_ptr, const_pointer_to, list_ptr, pointer_to from "@std/c.ms",
)

fn check_const(p ConstPtr[Int32]) Void {
	p.write(1)
	void p.cast[String]()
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
