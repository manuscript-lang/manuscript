// conform: tags=ownership,tier-core
// conform: phase=check
// A binding made from a bare name views that value; handing the name to a `move`
// parameter ends the value, so the binding cannot be read afterwards. Clone it, or
// finish with it first.
fn eat(text String) UInt {
	return text.length()
}

export fn main() UInt {
	var source = f"value{4}"
	view := source
	count := eat(source)
	print(view)
	return count
}
// expect-error: MS3000 13:14 cannot mutate or move `source` while it is borrowed (at 12:5); finish using the borrow first, or clone before mutating
