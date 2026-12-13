// conform: tags=testing,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

interface Greeter {
	fn label() String
	fn greeting() String {
		return f"hello, {self.label()}"
	}
	fn loud_greeting() String {
		return f"{self.greeting()}!"
	}
}

type Plain {
	name String
}

fn Plain.label() String {
	return self.name.clone()
}

type Custom {
	name String
}

fn Custom.label() String {
	return self.name.clone()
}

fn Custom.greeting() String {
	return f"yo, {self.name}"
}

fn greet_generic[G Greeter](g &G) String {
	return g.loud_greeting()
}

fn greet_dyn(g &Greeter) String {
	return g.loud_greeting()
}

interface Counter[T] {
	var fn next() T?
	var fn count() Int {
		var n = 0
		while self.next() != null {
			n += 1
		}
		return n
	}
}

type RangeIter {
	cur, stop Int
}

fn var RangeIter.next() Int? {
	if self.cur >= self.stop { return null }

	v := self.cur
	self.cur += 1
	return v
}

fn count_generic[C Counter[Int]](var c &C) Int {
	return c.count()
}

fn count_dyn(var c &Counter[Int]) Int {
	return c.count()
}

test "default interface methods direct, generic, and dynamic" {
	p := Plain(name: "world")
	expect_equal(p.greeting(), "hello, world")?
	expect_equal(p.loud_greeting(), "hello, world!")?
	expect_equal(greet_generic(p), "hello, world!")?
	expect_equal(greet_dyn(p), "hello, world!")?

	c := Custom(name: "world")
	expect_equal(c.greeting(), "yo, world")?
	expect_equal(c.loud_greeting(), "yo, world!")?
	expect_equal(greet_generic(c), "yo, world!")?
	expect_equal(greet_dyn(c), "yo, world!")?
	return ok(void)
}

test "generic interface default methods" {
	var r1 = RangeIter(cur: 0, stop: 5)
	expect_equal(r1.count(), 5)?

	var r2 = RangeIter(cur: 10, stop: 13)
	expect_equal(count_generic(r2), 3)?

	var r3 Counter[Int] = RangeIter(cur: 0, stop: 4)
	expect_equal(count_dyn(r3), 4)?
	return ok(void)
}
