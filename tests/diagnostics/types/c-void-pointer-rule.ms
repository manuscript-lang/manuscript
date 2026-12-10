// conform: tags=testing,tier-core
// conform: phase=check
import ConstPtr, Ptr from "@std/c.ms"

extern fn takes_void(p Ptr[Void]) Void

extern fn takes_int(p Ptr[Int32]) Void

extern fn takes_const_void(p ConstPtr[Void]) Void

fn check(a &Ptr[Int32], b &Ptr[Int64], c &ConstPtr[Int32]) Void {
	takes_void(a)
	takes_const_void(a)
	takes_const_void(c)
	takes_int(b)
	takes_void(c)

	v Ptr[Void] := a
	void v
}
// expect-error: MS3001 15:15 expected Ptr[Int32], found Ptr[Int] (in argument 'p' of takes_int)
// expect-error: MS3001 16:16 expected Ptr[Void], found ConstPtr[Int32] (in argument 'p' of takes_void)
// expect-error: MS3001 18:20 expected Ptr[Void], found Ptr[Int32] (in the initializer of 'v')
