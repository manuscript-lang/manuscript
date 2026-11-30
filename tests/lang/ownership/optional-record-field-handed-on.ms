// conform: tags=scope-cleanup,optional,records
// conform: phase=run
// An Optional record that hands a field on along one path closes its other resources there, and closes the whole
// record along the paths that keep it, whether a local or a `move` parameter holds it.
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

type Named {
	name String
	front Door
	back Door
}

fn make(n Int) Named? {
	if n < 0 {
		return null
	}
	return Named("named".repeat(2), Door(n), Door(n + 1))
}

fn back_of(move y Yard?, take Bool) Door? {
	if y != null {
		if take {
			return y.back
		}
	}
	return null
}

fn named_back(move y Named?, take Bool) Door? {
	if y != null {
		if take {
			return y.back
		}
	}
	return null
}

fn local_back(take Bool) Door? {
	y := make(10)
	if y != null {
		if take {
			return y.back
		}
	}
	return null
}

fn main() Void {
	print(f"taken {back_of(Yard(Door(1), Door(2)), true) != null}")
	print(f"kept {back_of(Yard(Door(3), Door(4)), false) == null}")
	print(f"named taken {named_back(make(5), true) != null}")
	print(f"named kept {named_back(make(7), false) == null}")
	print(f"local taken {local_back(true) != null}")
	print(f"local kept {local_back(false) == null}")
}
// expect-exit: 0
// expect-stdout: close 1
// expect-stdout: taken true
// expect-stdout: close 2
// expect-stdout: close 4
// expect-stdout: close 3
// expect-stdout: kept true
// expect-stdout: close 5
// expect-stdout: named taken true
// expect-stdout: close 6
// expect-stdout: close 8
// expect-stdout: close 7
// expect-stdout: named kept true
// expect-stdout: close 10
// expect-stdout: local taken true
// expect-stdout: close 11
// expect-stdout: close 11
// expect-stdout: close 10
// expect-stdout: local kept true
