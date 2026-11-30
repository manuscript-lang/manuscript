// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_fault from "@std/test/test.ms"

type Entry {
	name String
	weight Int
}

test "replace returns the old element and stores the new one" {
	var names = ["a", "b", "c"]
	expect_equal(names.replace(1, "x"), "b")?
	expect_equal(names.replace(-1, "z"), "c")?
	expect_equal(names, ["a", "x", "z"])?
}

test "replace moves owned records" {
	var entries = [Entry(name: "a", weight: 1), Entry(name: "b", weight: 2)]
	old := entries.replace(0, Entry(name: "c", weight: 3))
	expect_equal(old.name, "a")?
	expect_equal(entries[0].name, "c")?
	expect_equal(entries.length(), 2)?
}

test "replace takes an optional slot" {
	var slots List[String?] = ["a", "b"]
	taken := slots.replace(0, null)
	expect_equal(taken, "a")?
	expect_equal(slots, [null, "b"])?
}

test "swap exchanges two elements" {
	var items = ["a", "b", "c", "d"]
	items.swap(0, 3)
	expect_equal(items, ["d", "b", "c", "a"])?
	items.swap(-2, 1)
	expect_equal(items, ["d", "c", "b", "a"])?
	items.swap(2, 2)
	expect_equal(items, ["d", "c", "b", "a"])?
}

test "swap moves records without copying" {
	var entries = [Entry(name: "a", weight: 1), Entry(name: "b", weight: 2)]
	entries.swap(0, 1)
	expect_equal(entries[0].name, "b")?
	expect_equal(entries[1].weight, 1)?
}

test "replace takes a scalar optional slot" {
	var slots List[Int?] = [1, 2]
	expect_equal(slots.replace(1, null), 2)?
	expect_equal(slots, [1, null])?
}

test "swap exchanges scalars, counting negative indexes from the end" {
	var numbers = [1, 2, 3, 4]
	numbers.swap(0, 3)
	expect_equal(numbers, [4, 2, 3, 1])?
	numbers.swap(-3, -2)
	expect_equal(numbers, [4, 3, 2, 1])?
	numbers.swap(1, 1)
	expect_equal(numbers, [4, 3, 2, 1])?

	var flags = [true, false]
	flags.swap(0, -1)
	expect_equal(flags, [false, true])?
}

type Point {
	x, y Int
}

test "swap exchanges plain records and optional scalars in line" {
	var points = [Point(x: 1, y: 2), Point(x: 3, y: 4), Point(x: 5, y: 6)]
	points.swap(0, 2)
	points.swap(1, 1)
	points.swap(-2, 0)
	expect_equal(points, [Point(x: 3, y: 4), Point(x: 5, y: 6), Point(x: 1, y: 2)])?

	var slots List[Int?] = [1, null, 3]
	slots.swap(0, 1)
	slots.swap(2, 2)
	expect_equal(slots, [null, 1, 3])?
}

test "swap faults on an index outside the list and leaves the list unchanged" {
	var numbers = [1, 2, 3]
	void expect_fault(() => numbers.swap(0, 3))?
	void expect_fault(() => numbers.swap(-4, 1))?
	void expect_fault(() => numbers.swap(5, 0))?
	expect_equal(numbers, [1, 2, 3])?
}

test "replace stores plain records and scalars in line, counting negative indexes from the end" {
	var points = [Point(x: 1, y: 2), Point(x: 3, y: 4)]
	expect_equal(points.replace(-1, Point(x: 5, y: 6)), Point(x: 3, y: 4))?
	expect_equal(points.replace(0, Point(x: 7, y: 8)), Point(x: 1, y: 2))?
	expect_equal(points, [Point(x: 7, y: 8), Point(x: 5, y: 6)])?
}

test "replace of a plain value faults on an index outside the list and leaves the list unchanged" {
	var numbers = [1, 2, 3]
	void expect_fault(() => void numbers.replace(3, 9))?
	void expect_fault(() => void numbers.replace(-4, 9))?
	expect_equal(numbers, [1, 2, 3])?
}

test "replace taken as a function value answers a plain record" {
	var points = [Point(x: 1, y: 2), Point(x: 3, y: 4)]
	swap_in := points.replace
	expect_equal(swap_in(0, Point(x: 5, y: 6)), Point(x: 1, y: 2))?
	expect_equal(points, [Point(x: 5, y: 6), Point(x: 3, y: 4)])?
}
// expect-exit: 0
// expect-tests: passed=12 failed=0
