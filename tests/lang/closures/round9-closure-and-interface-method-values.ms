// conform: tags=closures,ownership,testing,tier-core
// conform: phase=test
// Runtime regression tests for Round 9 closure clone and interface bound method fixes:
// 1. Cloning a local scoped closure capturing an owned String does not leak memory.
// 2. Calling a bound `var fn` interface method mutates the receiver in place.
// 3. Calling a bound `fn move` interface method on a clonable interface twice clones safely.
import expect_equal from "@std/test/test.ms"

interface Counter {
	var fn bump() Void
	fn read() Int
}

type BoxCounter {
	n Int
}

fn var BoxCounter.bump() Void {
	self.n += 1
}

fn BoxCounter.read() Int {
	return self.n
}

interface Mover {
	move fn take() String
}

type Label {
	text String
}

fn move Label.take() String {
	return self.text
}

test "cloning a local scoped closure capturing an owned String does not leak" {
	s := "hello".repeat(16)
	f := () => s.length()
	g := f.clone()
	expect_equal(f(), 80)?
	expect_equal(g(), 80)?
}

test "bound var interface method mutates the receiver in place" {
	var c Counter = BoxCounter(n: 0)
	inc := c.bump
	inc()
	inc()
	expect_equal(c.read(), 2)?
}

test "bound move interface method on clonable interface can be called twice safely" {
	m Mover := Label(text: "abc".repeat(20))
	take := m.take
	first := take()
	second := take()
	expect_equal(first.length(), 60)?
	expect_equal(second.length(), 60)?
	expect_equal(first, second)?
}
