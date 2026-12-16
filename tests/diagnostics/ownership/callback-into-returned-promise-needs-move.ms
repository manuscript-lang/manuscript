// conform: tags=ownership,closures,tier-stdlib
// conform: phase=check
// A callback that ends up in the promise a function returns is kept, so the signature
// says `move`. A promise that is waited for inside the function only borrows the
// callback.
import Promise, promise from "@std/concurrency/promise.ms"

fn my(entry fn() Int!) Promise[Int] {
	return promise(() => entry())
}

fn fwd(entry fn() Int!) Promise[Int] {
	return promise(entry)
}

fn local(entry fn() Int!) Int! {
	p := promise(() => entry())
	return p.wait()
}

fn main() Void! {
	s := "hello".clone()
	p := my(() => ok(s.length().to_int() or 0))
	print(p.wait()?)

	q := fwd(() => ok(s.length().to_int() or 0))
	print(q.wait()?)
	print(local(() => ok(s.length().to_int() or 0))?)
	print(s)
}
// expect-error: MS3000 9:5 function parameter `entry` is captured by an escaping closure; mark it `move entry`
// expect-error: MS3000 13:12 cannot move borrowed value `entry` into a new owner; call `.clone()` to copy it, or mark the parameter `move`
// expect-error: MS3000 13:12 function parameter `entry` is moved here; mark it `move entry` in the signature
