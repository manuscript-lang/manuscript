// conform: tags=ownership,records
// conform: phase=check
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
	names.append("z")
	print(first)
	print(second)
}
// expect-error: MS3000 20:11 cannot mutate `names` while a borrow of it is still live; finish using the borrow first, or clone before mutating
