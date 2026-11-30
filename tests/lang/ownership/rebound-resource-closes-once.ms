// conform: tags=scope-cleanup,records
// conform: phase=run
// A resource bound to a new name at its last use moves there: the new name closes it
// once, or hands it or one of its fields on, and the old name closes nothing.
import Closeable from "@std/core.ms"

type Door {
	id Int
}

fn move Door.close() Void! {
	print(f"close {self.id}")
}

type Room {
	a Door
	b Door
	label String
}

type Yard {
	a Door
	b Door
}

fn whole() Yard {
	r := Yard(Door(1), Door(2))
	x := r
	return x
}

fn field() Door {
	r := Room(Door(3), Door(4), "room".repeat(8))
	x := r
	return x.b
}

fn plain_field() Door {
	r := Yard(Door(5), Door(6))
	x := r
	return x.a
}

fn kept() Void {
	d := Door(7)
	e := d
	print(e.id)
}

fn main() Void {
	_w := whole()
	_f := field()
	_p := plain_field()
	kept()
	print("end")
}
// expect-exit: 0
// expect-stdout: close 3
// expect-stdout: close 6
// expect-stdout: 7
// expect-stdout: close 7
// expect-stdout: end
// expect-stdout: close 5
// expect-stdout: close 4
// expect-stdout: close 2
// expect-stdout: close 1
