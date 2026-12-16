// conform: tags=ownership,optional,tier-core
// conform: phase=check
// `y := x or d` and `Box(x or d)` take the payload of `x`: a later read of `x` is a use after move.
type Box {
	s String
}

fn main() Void {
	x String? := f"s{1}"
	y := x or "d"
	print(y)
	print(x or "")
	z String? := f"t{2}"
	b := Box(z or "d")
	print(b.s)
	print(z or "")
}
// expect-exit: 0
