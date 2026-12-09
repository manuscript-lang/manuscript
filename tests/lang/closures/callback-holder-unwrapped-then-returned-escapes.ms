// conform: tags=closures,scope-cleanup,tier-core
// conform: phase=run
// A resource that holds a callback and is unwrapped with `?` before it is returned
// takes the captures with it.
type Job {
	id Int
	work fn() Int
}

type Duo {
	j Job
	n Int
}

fn move Job.close() Void! {
	print("close")
}

fn job(id Int, move work fn() Int) Job {
	return Job(id: id, work: work)
}

fn tryjob(id Int, move work fn() Int) Job! {
	return ok(Job(id: id, work: work))
}

fn maybe(id Int, move work fn() Int) Job? {
	return Job(id: id, work: work)
}

fn duo(id Int, move work fn() Int) Duo {
	return Duo(j: Job(id: id, work: work), n: 1)
}

fn move Job.bump() Job {
	return Job(id: self.id + 1, work: self.work)
}

fn build(seed Int) List[Int] {
	var xs List[Int] = []
	for i in 0..64 {
		xs.append(seed + i)
	}
	return xs
}

fn churn() Int {
	var all List[List[Int]] = []
	for i in 0..200 {
		all.append(build(7))
	}
	return all.length().to_int() or 0
}

fn mk() Job! {
	xs := build(1000)
	j := tryjob(1, () => xs[3])?
	return ok(j)
}

fn main() Void! {
	j := mk()?
	print(churn())
	print(j.work())
}
// expect-exit: 0
// expect-stdout: 200
// expect-stdout: 1003
// expect-stdout: close
