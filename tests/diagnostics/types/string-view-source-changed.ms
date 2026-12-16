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
// expect-error: MS3000 8:5 cannot mutate `text` while `word` still borrows it; finish using `word` first, or clone before mutating
