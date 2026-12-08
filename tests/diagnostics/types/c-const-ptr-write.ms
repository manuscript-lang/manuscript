// conform: tags=testing,tier-core
// conform: phase=check
// ms: allow_effect ffi
import ConstPtr, Ptr from "@std/c.ms"

extern type Inner {
	x Int32
}

extern type Rec {
	a Int64
	inner Inner
}

fn var Inner.bump() Void {
	self.x += 1
}

fn add_one(var n Int64) Void {
	n += 1
}

fn write_const(p ConstPtr[Rec]) Void {
	p.a = 1
	p.inner.x = 2
	add_one(p.a)
	p.inner.bump()
}

fn write_mutable(p Ptr[Rec]) Void {
	p.a = 1
	p.inner.x = 2
	add_one(p.a)
	p.inner.bump()
}
// expect-error: MS3000 24:7 cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory
// expect-error: MS3000 25:13 cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory
// expect-error: MS3000 26:15 cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory
// expect-error: MS3000 27:7 cannot assign through a ConstPtr, which is read-only; take a Ptr[T] to write C memory
