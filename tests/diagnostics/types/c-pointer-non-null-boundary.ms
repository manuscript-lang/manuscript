// conform: tags=testing,tier-core
// conform: phase=check
import ConstPtr, Ptr from "@std/c.ms"

extern type Node {
	next Ptr[Node]
	label ConstPtr[UInt8]
	nested Ptr[Ptr[Int32]]?
}

extern fn make_ptr() Ptr[Int32]

extern fn make_const() ConstPtr[UInt8]

extern fn fill_out(out Ptr[Ptr[Int32]]) Void

export fn main() Int {
	return 0
}
