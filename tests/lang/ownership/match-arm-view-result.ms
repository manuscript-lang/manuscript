// conform: tags=ownership,match,tier-core
// conform: phase=run
enum Shape {
	Items(items List[Int])
	Empty
}

fn total(value &Shape) Int {
	items := match value {
		Items(xs) => xs
		_ => return 0
	}

	var sum = 0
	for x in items { sum += x }
	return sum
}

fn main() Void {
	print(total(Items([1, 2, 3])))
	print(total(Empty))
}
// expect-exit: 0
// expect-stdout: 6
// expect-stdout: 0
