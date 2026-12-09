// conform: tags=ownership,closures,tier-core
// conform: phase=run
// A closure temporary that owns a resource closes at the end of the statement, also when the callee rebinds
// its function parameter to a local before calling it.
type Gate {
	name String
}

fn move Gate.close() Void! {
	print(f"close {self.name}")
}

fn open(n String) Gate {
	return Gate(name: n.clone())
}

fn run(f fn() UInt) UInt {
	g := f
	h := g
	return h() + g()
}

fn counter(move g Gate) fn() UInt {
	return () => g.name.length()
}

fn main() Void {
	for i in 0..2 {
		print(run(counter(open(f"x{i}"))))
		print("iter")
	}
	print("end")
}
// expect-exit: 0
// expect-stdout: 4
// expect-stdout: close x0
// expect-stdout: iter
// expect-stdout: 4
// expect-stdout: close x1
// expect-stdout: iter
// expect-stdout: end
