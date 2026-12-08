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
// expect-error: MS3000 10:10 `x` is moved here but used again at 12:11; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `x.clone()` only if a second owner is truly needed
// expect-error: MS3000 14:14 `z` is moved here but used again at 16:11; a value has one owner, so move it only at its last use, borrow it where it is only read, or reorder so the move is last; pass `z.clone()` only if a second owner is truly needed
