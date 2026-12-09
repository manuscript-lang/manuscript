// conform: tags=closures,scope-cleanup,tier-stdlib
// conform: phase=run
// A resource a call returns holds the callbacks moved into that call, as a closure
// holds its captures: while the resource stays in the scope, the callback borrows the
// locals it reads.
import Promise, promise from "@std/concurrency/promise.ms"

type Job {
	id Int
	work fn() Int
}

fn move Job.close() Void! {
	print(f"close {self.id}")
}

fn job(id Int, move work fn() Int) Job {
	return Job(id: id, work: work)
}

fn escapes() Promise[Int] {
	s := "hello".clone()
	return promise(() => ok(s.length().to_int() or 0))
}

fn main() Void! {
	s := "hello".clone()
	j := job(2, () => s.length().to_int() or 0)
	print(j.work())
	print(s)

	p := escapes()
	print(p.wait()?)
}
// expect-exit: 0
// expect-stdout: 5
// expect-stdout: hello
// expect-stdout: 5
// expect-stdout: close 2
