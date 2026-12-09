// conform: tags=lists,tier-stdlib
// conform: phase=test
import (
	expect_equal, expect_fault from "@std/test/test.ms",

	StdList from "@std/internal/list.ms",
)

type Item {
	name String
	n Int
}

test "append, at, set and pop on Int" {
	var xs = StdList[Int]()
	expect_equal(xs.is_empty(), true)?
	for i in 0..100 {
		xs.append(i * 3)
	}
	expect_equal(xs.length(), 100)?
	expect_equal(xs.at(99), 297)?
	xs.set(0, 7)
	expect_equal(xs.at(0), 7)?
	expect_equal(xs.pop() or -1, 297)?
	expect_equal(xs.length(), 99)?
}

test "values that own memory are dropped once" {
	var xs = StdList[Item]()
	for i in 0..50 {
		xs.append(Item(f"item {i}", i))
	}
	xs.set(3, Item("three", 33))
	expect_equal(xs.at(3).name, "three")?

	last := xs.pop()
	if last != null {
		expect_equal(last.name, "item 49")?
	}

	var total UInt = 0
	var i UInt = 0

	while i < xs.length() {
		total += xs.at(i).name.length()
		i += 1
	}

	expect_equal(total > 0, true)?
}

test "pop on empty is null" {
	var xs = StdList[String]()
	expect_equal(xs.pop() == null, true)?
}
