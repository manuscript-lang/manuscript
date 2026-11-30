// conform: tags=scope-cleanup,alternatives,match
// conform: phase=run
// An arm that hands on a field of a payload record closes the record's other resources once, and closes the whole
// record on a path that keeps it.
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

enum Gate {
	Shut(yard Yard)
	Empty
}

fn back_of(move g Gate, take Bool) Door? {
	match g {
		Shut(y) => {
			if take {
				return y.back
			}
			print("kept")
		}
		Empty => print("empty")
	}
	return null
}

fn main() Void {
	taken := back_of(Gate.Shut(Yard(Door(1), Door(2))), true)
	print(f"taken {taken != null}")
	kept := back_of(Gate.Shut(Yard(Door(3), Door(4))), false)
	print(f"kept {kept == null}")
}
// expect-exit: 0
// expect-stdout: close 1
// expect-stdout: taken true
// expect-stdout: kept
// expect-stdout: close 4
// expect-stdout: close 3
// expect-stdout: kept true
// expect-stdout: close 2
