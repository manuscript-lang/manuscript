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

fn take_text(text String) UInt {
	return text.length()
}

fn take_item(item Item) UInt {
	return item.name.length()
}

fn through_param(text &String) UInt {
	return take_text(text)
}

fn through_field(view &View) UInt {
	return take_item(view.item)
}

fn through_local(item &Item) UInt {
	view := View(item)
	return take_item(view.item)
}

fn main() Void {
	item := Item("a")
	print(through_param(item.label()))
	print(through_field(View(item)))
	print(through_local(item))
}
// expect-error: MS3000 25:12 cannot move borrowed value `text` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 29:12 cannot move borrowed value `view` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
