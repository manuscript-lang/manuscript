// conform: tags=modules,tier-core
// conform: phase=run
import Shape, Square, grow, pair from "./support/unit_contracts.ms"

// `shape = grow(shape, n)` moves the value into a function of another module and takes the result back.
fn regrow(var shape &Shape, n Int) Void {
	shape = grow(shape, n)
}

fn main() Int {
	both := pair(3)
	if both[0] != "a3" or both[1] != "b3" { return 1 }

	var shape Shape = Square(extra: 1)
	regrow(shape, 5)
	if shape.sides() != 7 { return 2 }

	return 0
}
// expect-exit: 0
