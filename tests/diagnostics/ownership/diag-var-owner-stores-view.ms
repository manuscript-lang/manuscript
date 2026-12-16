// conform: tags=ownership
// conform: phase=check
fn r(hold s &String) &String {
	return s
}

fn main() Void {
	base := "base"
	var x = "own"
	x = r(base)
	print(x)
}
// expect-error: MS3000 10:5 cannot move a borrowed value into a new owner; call `.clone()` to copy it
