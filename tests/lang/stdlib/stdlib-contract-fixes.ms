// conform: tags=testing,tier-stdlib
// conform: phase=test

import (
	c_str, c_wstr from "@std/c.ms",
	Matches from "@std/cli/command.ms",
	Deque from "@std/collections/deque.ms",
	Queue from "@std/collections/queue.ms",
	SortedMap, SortedSet from "@std/collections/sorted.ms",
	Promise, wait_first from "@std/concurrency/promise.ms",
	parse as parse_version from "@std/data/semver.ms",
	big_float_of_int from "@std/math/big.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

test "Matches.bool returns false when flag is absent" {
	m := Matches(values: {}, fields: {})
	expect_false(m.bool("verbose"))?
}

test "Version equals agrees with compare by ignoring build metadata" {
	a := parse_version("1.2.3+build.1")?
	b := parse_version("1.2.3+build.2")?
	expect_equal(a.compare(b), 0)?
	expect_true(a == b)?
}

test "BigFloat equals agrees with compare across precisions" {
	a := big_float_of_int(42, 64)
	b := big_float_of_int(42, 128)
	expect_equal(a.compare(b), 0)?
	expect_true(a == b)?
}

test "Deque and Queue equals compare logical elements regardless of ring offset" {
	var a = Deque[Int]()
	a.push_back(1)
	a.push_back(2)
	a.push_back(3)
	void a.pop_front()
	a.push_back(4)

	var b = Deque[Int]()
	b.push_back(2)
	b.push_back(3)
	b.push_back(4)
	expect_true(a == b)?

	var qa = Queue[Int]()
	void qa.enqueue(1)
	void qa.enqueue(2)
	void qa.dequeue()
	void qa.enqueue(3)

	var qb = Queue[Int]()
	void qb.enqueue(2)
	void qb.enqueue(3)
	expect_true(qa == qb)?
}

test "SortedMap and SortedSet equals compare logical entries regardless of chunk splits" {
	var a = SortedMap[Int, Int]()
	var b = SortedMap[Int, Int]()
	for i in 0..200 {
		a.add(i, i * 10)
	}

	for i in 0..200 {
		k := 199 - i
		b.add(k, k * 10)
	}

	expect_true(a == b)?

	var sa = SortedSet[Int]()
	var sb = SortedSet[Int]()

	for i in 0..200 {
		sa.add(i)
		sb.add(199 - i)
	}

	expect_true(sa == sb)?
}

test "c_str, c_wstr, and wait_first set Error.kind" {
	s_err := c_str("a\u{0}b")
	expect_true(s_err.is_error())?
	expect_equal(s_err.err().kind, "EINVAL")?

	w_err := c_wstr("a\u{0}b")
	expect_true(w_err.is_error())?
	expect_equal(w_err.err().kind, "EINVAL")?

	var empty List[Promise[Int]] = []
	wf_err := wait_first(empty)
	expect_true(wf_err.is_error())?
	expect_equal(wf_err.err().kind, "EINVAL")?
}
