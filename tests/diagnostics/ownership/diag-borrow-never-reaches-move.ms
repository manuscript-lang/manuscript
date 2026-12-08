// conform: tags=diagnostics,ownership,tier-core
// conform: phase=check
// conform: origin=design/proposals/borrowed-fields-and-looks.md
type Item {
	name String
}

type View {
	item &Item
}

fn hold Item.label() &String {
	return self.name
}

fn take_text(move text String) Int {
	return text.length()
}

fn take_item(move item Item) Int {
	return item.name.length()
}

fn through_param(text String) Int {
	return take_text(text)
}

fn through_field(view View) Int {
	return take_item(view.item)
}

fn through_local(item Item) Int {
	view := View(item)
	return take_item(view.item)
}

fn main() Void {
	item := Item("a")
	print(through_param(item.label()))
	print(through_field(View(item)))
	print(through_local(item))
}
// expect-error: MS3000 25:22 `text` is a view of another value, not an owner, and cannot be moved here; take the owner with `move` (the caller moves it at its last use), or keep it a borrow and read it in place; `text.clone()` is the last resort
// expect-error: MS3000 29:27 `view.item` looks at a value its record does not own (the field is written `&`), so a new owner needs a copy; use it in place, or write `view.item.clone()` only if a second owner is truly needed
// expect-error: MS3000 34:27 `view.item` looks at a value its record does not own (the field is written `&`), so a new owner needs a copy; use it in place, or write `view.item.clone()` only if a second owner is truly needed
