// conform: tags=lists,tier-stdlib
// conform: phase=test
import (
	expect_equal, expect_fault from "@std/test/test.ms",

	StdList from "@std/internal/runtime/list.ms",
)

type Item {
	name String
	n Int
}

type Box {
	items StdList[Item]
	label String
}

fn fill(n Int) StdList[Item] {
	var xs = StdList[Item]()
	for i in 0..n {
		xs.append(Item(f"item {i}", i))
	}
	return xs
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

test "an appended value belongs to the list" {
	var xs = StdList[String]()
	for i in 0..6 {
		xs.append(f"string number {i}, long enough to live on the heap")
	}

	other := f"a later string that would reuse freed memory {xs.length()}"
	expect_equal(xs.at(0), "string number 0, long enough to live on the heap")?
	expect_equal(xs.at(5), "string number 5, long enough to live on the heap")?
	expect_equal(other.length() > 0, true)?
}

test "clone copies every value and equals compares them" {
	xs := fill(20)
	var ys = xs.clone()
	expect_equal(xs == ys, true)?
	ys.append(Item("more", 1))
	expect_equal(xs == ys, false)?
	expect_equal(ys.length(), 21)?
	expect_equal(xs.length(), 20)?
}

test "drops inside records, lists, options and itself" {
	b := Box(fill(5), "box")
	c := b.clone()
	expect_equal(c.items.at(4).name, "item 4")?

	var many = [fill(1), fill(2)]
	many.append(fill(3))

	copy := many.clone()
	expect_equal(copy[2].length(), 3)?

	maybe StdList[Item]? := fill(4)
	if maybe != null { expect_equal(maybe.length(), 4)? }

	var nested = StdList[StdList[Item]]()
	nested.append(fill(2))
	nested.append(fill(3))
	nested.set(0, fill(7))
	expect_equal(nested.at(0).length(), 7)?
	expect_equal(nested.clone() == nested, true)?
}

test "a moved or replaced list is dropped once" {
	var xs = fill(3)
	ys := xs
	expect_equal(ys.length(), 3)?
	xs = fill(2)
	expect_equal(xs.length(), 2)?
}
