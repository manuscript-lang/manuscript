// conform: tags=match,ownership,tier-core
// conform: phase=run
// A match on a `move` parameter at its last use gives each arm the payload: a field the
// arm hands on moves out of it instead of being copied, in a plain or generic function.
type Slot[V] {
	value V
	other List[Int]
}

fn take(move taken Slot[String]?) String {
	match taken {
		null => return "none"
		slot => return slot.value
	}
}

fn take_ok[V](move taken Slot[V]?) V! {
	match taken {
		null => return error(Error("gone"))
		slot => return ok(slot.value)
	}
}

fn main() Void {
	print(take(Slot("plain", [1])))
	print(take(null))
	print(take_ok(Slot("generic", [2])).get())
}
// expect-exit: 0
// expect-stdout: plain
// expect-stdout: none
// expect-stdout: generic
