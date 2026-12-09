// conform: tags=testing,tier-core
// conform: phase=check
// A view borrows its receiver: changing the receiver while the view is still used is
// rejected.
export fn main() UInt {
	var text = "hello world"
	word := text.view(0, 5)
	text = "other"
	return word.length()
}
// expect-error: MS3000 8:5 cannot reassign `text` while `word` borrows it (binding of a part of it, at 7:5); finish using `word` before this, or reorder so the change comes after its last use; end its initializer with `.clone()` only if it needs its own value
