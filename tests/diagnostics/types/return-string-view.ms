// conform: tags=testing,tier-core
// conform: phase=check
// A returned `String` is owned, but `view` only borrows its receiver, so returning one
// (of a local or of a parameter) is rejected; copy it with `.clone()` after the view.
fn result() String {
	text := "hello world"
	return text.view(1, 5)
}

export fn main() UInt {
	return result().length()
}
// expect-error: MS3000 7:17 cannot return a view of `text`: a returned `String` is owned and a view only borrows `text`; return the owner itself (`move` it at its last use), build the result directly, or return the view with a `hold` parameter and `&` result so the caller borrows it too
