// removed: Result[Int].ok(1)
// use: Result has no qualified cases
// fix: none: the type may have to move onto the binding, which is written by hand
fn main() Int {
	r := Result[Int].ok(1)
	return r.get_or(0)
}
