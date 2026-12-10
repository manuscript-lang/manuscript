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
// expect-error: MS3000 12:29 `trim` returns a reference into `label.name`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
// expect-error: MS3000 13:17 `trim` returns a reference into `text`, which this position would keep; use it in place, `move` the owner instead, or store `.clone()` of it only as a last resort
