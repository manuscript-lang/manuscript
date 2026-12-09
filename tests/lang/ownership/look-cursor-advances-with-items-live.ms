// conform: tags=ownership,records
// conform: phase=run
type Cursor {
	items &List[String]
	at UInt
}

fn var Cursor.next() &String? {
	if self.at >= self.items.length() { return null }

	self.at += 1
	return self.items[self.at - 1]
}

fn main() Void {
	var names = ["a", "b"]
	var c = Cursor(names, 0)
	first := c.next()
	second := c.next()
	print(first)
	print(second)
}
// expect-exit: 0
// expect-stdout: some(a)
// expect-stdout: some(b)
