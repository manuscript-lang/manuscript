// conform: tags=scope-cleanup,tier-core
// conform: phase=check
// A name bound to an owner that is read again views it: a resource field of the view
// stays with the owner, so handing it to a new owner would close it twice.
import Closeable from "@std/core.ms"

type Door {
	id Int
}

fn move Door.close() Void! {
	print(f"close {self.id}")
}

type Yard {
	a Door
	b Door
}

type Box {
	d Door
}

fn keep(move d Door) Void {
	print(d.id)
}

fn main() Void {
	r := Yard(Door(1), Door(2))
	x := r
	keep(x.a)
	b := Box(x.b)
	print(r.a.id)
	print(b.d.id)
}
// expect-error: MS3000 31:12 `x.a` belongs to `x`, so a new owner would close it a second time; use it in place
// expect-error: MS3000 32:16 `x.b` belongs to `x`, so a new owner would close it a second time; use it in place
