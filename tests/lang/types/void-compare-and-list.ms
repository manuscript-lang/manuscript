// conform: tags=types,lists,tier-core
// conform: phase=run
fn unit() Void {
	return
}

fn main() Void {
	a := unit()
	b := unit()
	print(a == b)
	print(a != b)

	var xs = List[Void]()
	xs.append(void)
	xs.append(void)
	print(xs.length())
}
// expect-exit: 0
// expect-stdout: true
// expect-stdout: false
// expect-stdout: 2
