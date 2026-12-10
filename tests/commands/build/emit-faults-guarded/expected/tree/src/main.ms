fn pick(items &List[Int], index UInt) Int {
	if index >= items.length() { return 0 }
	return items[index]
}

fn main() Int {
	return pick([1, 2, 3], 1)
}
