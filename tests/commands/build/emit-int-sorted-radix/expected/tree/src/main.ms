// `sorted()` on Ints compares with `Int.compare`, `b2i(a > b) - b2i(a < b)`: the order is
// plain ascending, so both sorts become the runtime's integer sort, not a comparator sort.
fn main() Void {
	xs := [3, 1, 2]
	up := xs.sorted()
	down := xs.sorted((a, b) => b.compare(a))
	print(up[0] + down[0])
}
