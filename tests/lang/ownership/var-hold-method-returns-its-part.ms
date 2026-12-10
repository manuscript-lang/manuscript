// conform: tags=ownership,tier-core
// conform: phase=run
// A `fn var hold` method returns a part of its receiver without moving it out (issue
// 8751).
type Box {
	items List[Int]
}

fn var hold Box.list() &List[Int] {
	return self.items
}

export fn main() Void {
	var b = Box([1])
	print(b.list().length())
}
// expect-exit: 0
// expect-stdout: 1
