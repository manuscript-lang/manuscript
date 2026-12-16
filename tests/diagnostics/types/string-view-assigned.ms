// conform: tags=testing,tier-core
// conform: phase=check
// A native view assigned to a field or an owning `var` is kept by it: `.clone()` keeps
// the text.
type Label {
	name String
}

export fn main() UInt {
	var label = Label("  hello  ")
	var text = "  world  "
	label.name = label.name.trim()
	text = text.trim()
	return label.name.length() + text.length()
}
// expect-error: MS3000 12:5 cannot move a borrowed value into a new owner; call `.clone()` to copy it
// expect-error: MS3000 13:5 cannot move a borrowed value into a new owner; call `.clone()` to copy it
