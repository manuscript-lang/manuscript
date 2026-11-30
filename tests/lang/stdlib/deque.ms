// conform: tags=optional,stdlib-deque,stdlib-testing,testing,tier-stdlib
// conform: phase=test
import (
	Deque from "@std/collections/deque.ms",
	panic from "@std/core.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

test "both ends push and pop" {
	var d = Deque[Int]()
	expect_true(d.is_empty())?
	expect_equal(d.pop_front(), null)?
	expect_equal(d.pop_back(), null)?
	d.push_back(2)
	d.push_back(3)
	d.push_front(1)
	d.push_front(0)
	expect_equal(d.to_list(), [0, 1, 2, 3])?
	expect_equal(d.front(), 0)?
	expect_equal(d.back(), 3)?
	expect_equal(d.pop_front(), 0)?
	expect_equal(d.pop_back(), 3)?
	expect_equal(d.length(), 2)?
}

test "indexed reads follow the front" {
	var d = Deque[String]()
	for name in ["b", "c", "d"] {
		d.push_back(name)
	}
	d.push_front("a")
	expect_equal(d.get(0), "a")?
	expect_equal(d.get(3), "d")?
	expect_equal(d.get(4), null)?
	expect_equal(d.get(-1), "d")?
	expect_equal(d.get(-5), null)?
}

test "wraps around and grows past the first buffer" {
	var d = Deque[Int]()
	var expected List[Int] = []

	for i in 0..100 {
		d.push_back(i)
		d.push_front(-i)
		expected.append(i)
		expected.prepend(-i)

		if i % 3 == 0 {
			expect_equal(d.pop_front(), expected[0])?
			expected = expected.drop(1)
			expect_equal(
				d.pop_back(),
				expected.pop() or panic("called Optional.get() on null"),
			)?
		}
	}

	expect_equal(d.to_list(), expected)?
}

test "a copy is independent and clear empties" {
	var d = Deque[Int]()
	d.push_back(1)

	var e = d.clone()
	e.push_back(2)
	expect_equal(d.to_list(), [1])?
	expect_equal(e.to_list(), [1, 2])?
	e.clear()
	expect_true(e.is_empty())?
	e.push_front(7)
	expect_equal(e.to_list(), [7])?
}

test "optional elements keep none distinct from absent" {
	var d = Deque[Int?]()
	d.push_back(null)
	expect_equal(d.length(), 1)?

	present_none Int? := null
	expect_equal(d.pop_front(), present_none)?
	expect_equal(d.pop_front(), null)?
}

test "grow preserves order for start == 0, shorter prefix, and shorter suffix" {
	// start == 0
	var a = Deque[Int]()
	for i in 0..9 {
		a.push_back(i)
	}
	expect_equal(a.to_list(), [0, 1, 2, 3, 4, 5, 6, 7, 8])?

	// shorter prefix (start = 1 on capacity 4 -> grow to 8)
	var b = Deque[Int]()
	for i in 0..4 {
		b.push_back(i)
	}
	expect_equal(b.pop_front(), 0)?
	b.push_back(4)
	b.push_back(5)
	expect_equal(b.to_list(), [1, 2, 3, 4, 5])?

	// shorter suffix (start = 3 on capacity 4 -> grow to 8)
	var c = Deque[Int]()
	for i in 0..4 {
		c.push_back(i)
	}
	expect_equal(c.pop_front(), 0)?
	expect_equal(c.pop_front(), 1)?
	expect_equal(c.pop_front(), 2)?
	c.push_back(4)
	c.push_back(5)
	c.push_back(6)
	c.push_back(7)
	expect_equal(c.to_list(), [3, 4, 5, 6, 7])?
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
