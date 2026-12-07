// conform: tags=lists,ownership,tier-core
// conform: phase=run
type Door {
	id Int
	closed Bool = false
}

fn move Door.close() Void! {
	if not self.closed { self.closed = true }
}

fn main() Void {
	var items = [Door(1)]
	items.prepend(Door(2))
	items.insert(1, Door(3))
	print(items.length())
	print(items[0].id)
	print(items[1].id)
	print(items[2].id)
}
// expect-exit: 0
// expect-stdout: 3
// expect-stdout: 2
// expect-stdout: 3
// expect-stdout: 1
