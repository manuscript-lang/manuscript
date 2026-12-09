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
// expect-error: MS3000 9:18 cannot return a view of `bytes`: a returned `Bytes` is owned and a view only borrows `bytes`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too
