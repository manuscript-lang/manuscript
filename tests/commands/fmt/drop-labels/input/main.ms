fn pair(key, other Int) Int {
	return key + other
}

fn make_simd(fill Int32) Simd[Int32, 4] {
	return Simd[Int32, 4](fill: fill)
}

fn main() Void {
	key := 1
	reserve UInt := 4
	fill := 7
	xs := List[Int](reserve: reserve)
	arr := Array[Int, 4](fill: fill)
	vec := make_simd(3)
	print(f"{pair(key: key, other: 2)} {xs.length()} {arr.length()} {vec.length()}")
}
