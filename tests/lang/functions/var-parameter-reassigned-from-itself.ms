// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A var parameter is the caller's value and cannot be moved out of the function, except
// into the right side of an assignment to itself, which refills it before the caller
// sees it.

interface Counter {
	var fn bump() Void
	fn count() Int
}

type Box {
	n Int
}

fn var Box.bump() Void {
	self.n += 1
}

fn Box.count() Int {
	return self.n
}

// Passes everything on to `inner` and counts the calls it saw.
type Wrap {
	inner Counter
	calls Int
}

fn var Wrap.bump() Void {
	self.inner.bump()
	self.calls += 1
}

fn Wrap.count() Int {
	return self.inner.count() * 10 + self.calls
}

fn twice(var c &Counter) Void {
	c.bump()
	c.bump()
}

fn wrapped(var c &Counter, next fn(var &Counter) Void) Void {
	// The wrapper owns the counter it was handed and takes its place.
	c = Wrap(inner: c, calls: 0)
	next(c)
}

fn rewrap(var xs &List[Int]) Void {
	xs = [(xs.length().to_int() or 0), xs[0]]
}

test "a var parameter of an interface type is wrapped in place" {
	var b Counter = Box(n: 0)
	twice(b)
	wrapped(b, twice)
	expect_equal(b.count(), 42)?
}

test "the concrete receiver is recovered by a contract type match" {
	var b Counter = Box(n: 0)
	wrapped(b, twice)

	match b {
		Wrap(w) => expect_equal(w.calls, 2)?
		_ => expect_equal(0, 1)?
	}
}

test "a var parameter of a one-owner type is rebuilt from itself" {
	var xs = [7, 2, 3]
	rewrap(xs)
	expect_equal(xs, [3, 7])?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
