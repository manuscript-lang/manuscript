// conform: tags=closures,scope-cleanup,tier-core
// conform: phase=run
// A callback moved into a call that also takes a `var` argument can be stored there, so
// it escapes and takes its captures with it.
type Job {
	id Int
}

fn move Job.close() Void! {
	print("close")
}

fn reg(move f fn() Int, var sink &List[fn() Int]) Job {
	sink.append(f)
	return Job(id: 1)
}

fn build(seed Int) List[Int] {
	var xs List[Int] = []
	for i in 0..64 {
		xs.append(seed + i)
	}
	return xs
}

fn fill(var sink &List[fn() Int]) Void {
	xs := build(1000)
	j := reg(() => xs[3], sink)
	print(j.id)
}

fn main() Void! {
	var sink List[fn() Int] = []
	fill(sink)

	var all List[List[Int]] = []
	for i in 0..200 {
		all.append(build(7))
	}
	print(sink[0]())
	print(all.length())
}
// expect-exit: 0
// expect-stdout: 1
// expect-stdout: close
// expect-stdout: 1003
// expect-stdout: 200
