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
// expect-error: MS3000 8:7 the body keeps `entry`, so the signature must say so: write `move entry fn(...) Type`
// expect-error: MS3000 12:8 the body keeps `entry`, so the signature must say so: write `move entry fn(...) Type`
