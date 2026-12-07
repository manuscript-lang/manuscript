// conform: tags=testing,tier-core
// conform: phase=check
import ConstPtr, Ptr from "@std/c.ms"

extern fn takes_void(p Ptr[Void]) Void

extern fn takes_int(p Ptr[Int32]) Void

extern fn takes_const_void(p ConstPtr[Void]) Void

fn check(a Ptr[Int32], b Ptr[Int64], c ConstPtr[Int32]) Void {
	takes_void(a)
	takes_const_void(a)
	takes_const_void(c)
	takes_int(b)
	takes_void(c)

	v Ptr[Void] := a
	void v
}
