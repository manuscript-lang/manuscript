// conform: tags=scope-cleanup,tier-core
// conform: phase=check
// A resource field handed to a new owner leaves a `var` record only at the record's last use: read again afterwards,
// the record would close the field a second time. Take it with a binding and refill it to keep using the record.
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

fn keep(d Door) Door {
	return d
}

fn main() Void {
	var r = Room(Door(1), Door(2))
	k := keep(r.main)
	print(f"{r.side.id} {k.id}")
}
// expect-exit: 0
