// conform: tags=scope-cleanup,records,mutation
// conform: phase=run
// A resource field taken from a `var` record at the record's last use leaves the record: the rest of the record
// closes there, and the field closes once, with its new owner. Reassigning the record from its own field does the same, and a field taken then refilled closes once.
import Closeable from "@std/core.ms"

type Door {
	id Int
}

fn move Door.close() Void! {
	print(f"close {self.id}")
}

type Room {
	side Door
	main Door
}

type Named {
	name String
	main Door
}

fn plain_main() Door {
	var r = Room(Door(1), Door(2))
	return r.main
}

fn named_main() Door {
	var r = Named("named".repeat(2), Door(3))
	return r.main
}

fn maybe_main(take Bool) Door? {
	var r = Room(Door(4), Door(5))
	r.side = Door(6)
	if take {
		return r.main
	}
	return null
}

fn keep(move d Door) Door {
	return d
}

fn main() Void {
	a := plain_main()
	print(f"plain {a.id}")
	b := named_main()
	print(f"named {b.id}")
	c := maybe_main(true)
	print(f"taken {c != null}")
	d := maybe_main(false)
	print(f"kept {d == null}")
	var r = Room(Door(7), Door(8))
	r = Room(r.main, Door(9))
	print(f"reassigned {r.side.id}")
	var s = Room(Door(10), Door(11))
	taken := s.main
	s.main = Door(12)
	print(f"refilled {s.main.id} {keep(taken).id}")
}
// expect-exit: 0
// expect-stdout: close 1
// expect-stdout: plain 2
// expect-stdout: named 3
// expect-stdout: close 6
// expect-stdout: close 4
// expect-stdout: taken true
// expect-stdout: close 4
// expect-stdout: close 5
// expect-stdout: close 6
// expect-stdout: kept true
// expect-stdout: reassigned 8
// expect-stdout: refilled 12 11
// expect-stdout: close 11
// expect-stdout: close 12
// expect-stdout: close 10
// expect-stdout: close 7
// expect-stdout: close 9
// expect-stdout: close 8
// expect-stdout: close 5
// expect-stdout: close 3
// expect-stdout: close 2
