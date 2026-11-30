// conform: tags=scope-cleanup,records
// conform: phase=run
// A method that takes its receiver by `move` owns it, as a `move` parameter is owned:
// it may return a field without `hold`, and the receiver's other resources close. A `move` parameter or receiver
// that hands a field on along one path still closes its resources along the others.
import Closeable from "@std/core.ms"

type Door {
	id Int
}

fn move Door.close() Void! {
	print(f"close {self.id}")
}

type Yard {
	front Door
	back Door
}

fn move Yard.take_front() Door {
	return self.front
}

fn move Yard.first() Door? {
	if self.front.id > 0 {
		return self.front
	}
	return null
}

fn swap(move y Yard) Yard {
	return Yard(y.back, y.front)
}

type Named {
	name String
	door Door
}

fn move Named.take_name() String {
	return self.name
}

fn main() Void {
	front := Yard(Door(1), Door(2)).take_front()
	print(f"kept {front.id}")
	name := Named("named".repeat(2), Door(3)).take_name()
	print(name)
	none := Yard(Door(-4), Door(5)).first()
	print(f"none {none == null}")
	swapped := swap(Yard(Door(6), Door(7)))
	print(f"swapped {swapped.front.id}")
}
// expect-exit: 0
// expect-stdout: close 2
// expect-stdout: kept 1
// expect-stdout: close 3
// expect-stdout: namednamed
// expect-stdout: close 5
// expect-stdout: close -4
// expect-stdout: none true
// expect-stdout: swapped 7
// expect-stdout: close 6
// expect-stdout: close 7
// expect-stdout: close 1
