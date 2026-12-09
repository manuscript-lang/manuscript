// conform: tags=control-flow,tier-core
// conform: phase=check
// conform: origin=ms-check/tests/messages.rs
export fn main() Int {
	var total = [1, 2].sum()
	for i in [3, 4] {
		total += i
	}

	x0 := 1
	void x0

	if total > 0 {
		x := 2
		total += x
	}

	return total
}
// expect-exit: 0
