// conform: tags=ownership,optional
// conform: phase=run
// A field taken from a narrowed `move` Optional parameter leaves its payload; the other path drops the parameter.
type Slot {
	value String
	other List[Int]
}

fn take(move taken Slot?) String {
	if taken != null {
		return taken.value
	}
	return "none"
}

fn main() Void {
	print(take(Slot("x", [1])))
	print(take(null))
}
// expect-exit: 0
// expect-stdout: x
// expect-stdout: none
