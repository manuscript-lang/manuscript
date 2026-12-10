fn total(items &List[Int]) UInt {
	print(items.length())
	return items.length()
}

fn main() Int {
	return total([1, 2]).to_int() or 0
}
