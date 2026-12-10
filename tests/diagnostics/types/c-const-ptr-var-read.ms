// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import (ConstPtr, Ptr from "@std/c.ms")

extern type Rec {
	a, b Int64
}

fn change(p &ConstPtr[Rec], q &Ptr[Rec], n &ConstPtr[Int64]) Int64 {
	var r = p.read()
	var w = q.read()
	w.a = 1
	var copy = n.read()
	copy += 1
	return r.a + copy
}
// expect-error: MS3000 11:15 `var` borrows what a ConstPtr points at to change it, but a ConstPtr is read-only; bind it with `:=`, or take a Ptr[T] to change C memory
