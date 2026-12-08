// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import ConstPtr, Ptr from "@std/c.ms"

extern type Rec {
	small[2]Int16
}

fn write_const(p ConstPtr[Rec]) Void {
	p.small[0] = 3
}

fn write_mutable(p Ptr[Rec]) Void {
	p.small[0] = 3
}
// expect-error: MS3000 11:7 cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory
