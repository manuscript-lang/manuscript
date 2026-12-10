// conform: tags=faults,tier-io
// conform: phase=run
import Placement, PromiseOptions, promise from "@std/concurrency/promise.ms"

// A fault inside a promise's body ends that task: the function it happens in returns,
// each caller leaves in turn, and `wait` reports an error. The program goes on.
fn over(n Int) Int {
	return n * 4611686018427387904 * 4
}

fn idx(xs &List[Int], i Int) Int {
	return xs[i] + 1
}

fn div(a, b Int) Int {
	return a / b
}

fn deep(n Int) Int {
	if n == 0 { return div(1, 0) }
	return deep(n - 1) + 1
}

fn via_closure() Int {
	f := fn(x Int) Int => return idx([1, 2, 3], x)
	return f(9)
}

fn shrink() Int {
	var xs = [1, 2, 3]
	xs.insert(9, 0)
	return 7
}

fn run(label &String, move body fn() Int!) Void {
	r := promise(body).wait()
	print(f"{label} ok={r.is_ok()}")
}

fn main() Int {
	run("overflow", fn() Int! => ok(over(3)))
	run("index", fn() Int! => ok(idx([1, 2], 5)))
	run("division", fn() Int! => ok(div(4, 0)))
	run("deep", fn() Int! => ok(deep(50)))
	run("closure", fn() Int! => ok(via_closure()))
	run("panic", fn() Int! => ok(shrink()))
	run("fine", fn() Int! => ok(idx([1, 2], 1)))
	return 0
}
