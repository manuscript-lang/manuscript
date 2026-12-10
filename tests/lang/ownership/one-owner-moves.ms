// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

// Lowering moves or lends a value with one owner where the program wrote no `.clone()`:
// `pop` takes the element out of the list, `get` on an owned optional or result hands the
// payload over and on a borrowed one lends it, a native lend such as `get(i)` is a
// lending result, and a function value with defaults passes a supplied argument
// through.
// `make copy-check` sweeps this fixture for implicit copies.

type Counter {
	values List[Int]
}

fn Counter.read() Int {
	return self.values[0]
}

fn counter(n Int) Counter {
	return Counter(values: [n])
}

type Ring {
	slots List[Counter?]
	size Int
}

fn hold Ring.at(index Int) &Counter? {
	if index < 0 or index >= self.size { return null }
	return self.slots[index]
}

fn maybe(n Int) Counter? {
	if n < 0 { return null }
	return counter(n)
}

fn make(n Int) Counter! {
	if n < 0 { return error(Error("negative")) }
	return ok(counter(n))
}

fn total(counters &List[Counter], scale Int = 1) Int {
	var sum = 0
	for c in counters { sum += c.read() * scale }
	return sum
}

test "pop moves the element out of the list" {
	var counters = [counter(1), counter(2), counter(3)]
	var seen List[Int] = []

	while not counters.is_empty() {
		c := counters.pop()
		if c != null { seen.append(c.read()) }
	}

	expect_equal(seen, [3, 2, 1])?
	expect_equal(counters.length(), 0)?
}

test "get on an owned optional hands the payload over" {
	taken := maybe(6) or panic("called get() on null")
	expect_equal(taken.read(), 6)?

	later := maybe(9) or panic("called get() on null")
	expect_equal(later.read(), 9)?
}

test "get on a borrowed result lends the payload" {
	r := make(7)
	expect_true(not r.is_error() and r.get().read() == 7)?
	expect_equal(r.get().read(), 7)?
}

test "a native lend beside a none path still lends" {
	slots List[Counter?] := [counter(8), null]
	ring := Ring(slots: slots, size: 2)
	c := ring.at(0)
	if c != null { expect_equal(c.read(), 8)? }
	expect_true(ring.at(1) == null)?
	expect_true(ring.at(5) == null)?
}

test "a function value with defaults passes a supplied argument through" {
	alias := total
	counters := [counter(1), counter(2)]
	expect_equal(alias(counters), 3)?
	expect_equal(alias(counters, 10), 30)?
	expect_equal(counters.length(), 2)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
