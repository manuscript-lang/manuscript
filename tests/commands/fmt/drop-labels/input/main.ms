fn pair(key, other Int) Int {
	return key + other
}

fn main() Void {
	key := 1
	reserve UInt := 4
	xs := List[Int](reserve: reserve)
	print(f"{pair(key: key, other: 2)} {xs.length()}")
}
