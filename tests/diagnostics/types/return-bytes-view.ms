// conform: tags=testing,tier-stdlib
// conform: phase=check
// A returned `Bytes` is owned, but `view` only borrows its receiver, so returning one
// (of a local or of a parameter) is rejected; copy it with `.clone()` after the view.
import Bytes from "@std/bytes.ms"

fn result() Bytes {
	bytes := Bytes([10, 20, 30])
	return bytes.view(1, 3)
}

export fn main() UInt {
	return result().length()
}
// expect-error: MS3000 9:5 returned borrow outlives local `bytes`; return an owned `.clone()` instead
