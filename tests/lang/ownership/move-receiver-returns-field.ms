// conform: tags=scope-cleanup,records
// conform: phase=run
// A method that takes its receiver by `move` owns it, as a `move` parameter is owned:
// it may return a field without `hold`, and the receiver's other resources close.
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
}
// expect-exit: 0
// expect-stdout: close 2
// expect-stdout: kept 1
// expect-stdout: close 3
// expect-stdout: namednamed
// expect-stdout: close 1
