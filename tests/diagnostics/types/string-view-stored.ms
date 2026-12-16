// conform: tags=testing,tier-core
// conform: phase=check
// A view cannot be stored where an owner is needed: `.clone()` keeps the text.
export fn main() UInt {
	text := "hello world"
	var words = List[String]()
	words.append(text.view(0, 5))
	return words.length()
}
// expect-error: MS3000 7:11 cannot move a borrowed value into a new owner; call `.clone()` to copy it
