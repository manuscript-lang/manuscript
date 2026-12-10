// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_false, fail from "@std/test/test.ms",
)

enum Shape {
	Circle(radius Float)
}

type Point {
	x, y Int
}

fn roll(i Int) Int! => ok(i)

fn count(values &List[String]) Int => (values.length().to_int() or 0)

fn update[K Hashable, V Clonable](var values &Map[K, V], key &K, value &V) Map[K, V] {
	values.add(key, value)
	return values.clone()
}

test "issue 187 programs need no collection imports" {
	shapes := [Shape.Circle(1.0)]
	expect_false(shapes.length() != 1 or count(["/var", "log"]) != 2)?

	var rolls List[Int] = []

	for i in 0..5 {
		if n := roll(i) {
			rolls.append(n)
		} else {
			return fail("roll")
		}
	}

	expect_equal(rolls.length(), 5)?

	var points = Map[Point, Int]()
	points.add(Point(1, 2), 7)
	expect_equal(points[Point(1, 2)], 7)?

	nested List[Map[String, List[Int]]] := [{}, {"a": []}]
	expect_equal(nested[1]["a"].length(), 0)?
}

test "map add retains clones and insertion order" {
	var values = {"a": 1, "b": 2}
	copy := values.clone()
	values.add("a", 3)
	values.add("c", 4)
	values.add(value: 5, key: "b")
	values.add("d", 6)
	values.add(value: 7, key: "a")
	values.add("e", 8)
	expect_equal(values.keys(), ["a", "b", "c", "d", "e"])?
	expect_equal(values.values(), [7, 5, 4, 6, 8])?
	expect_false(copy.keys() != ["a", "b"] or copy.values() != [1, 2])?
	values.remove("b")
	values.add("b", 9)
	expect_equal(values.keys(), ["a", "c", "d", "e", "b"])?

	var payload = [1]
	var nested = Map[Int, List[Int]]()
	nested.add(1, payload.clone())
	payload.append(2)
	expect_equal(nested[1], [1])?
	expect_equal(payload, [1, 2])?
}

test "map add retains optional wrapping and generic bound calls" {
	var values = Map[Int?, Int?]()
	values.add(1, 2)
	values.add(value: 3, key: 1)
	values.add(4, 5)
	expect_equal(values[1] or panic("called get() on null"), 3)?
	expect_equal(values[4] or panic("called get() on null"), 5)?

	var generic = update[Int?, Int?](values, 6, 7)
	generic.add(8, 9)
	expect_false(
		(generic[6] or panic("called get() on null")) != 7 or (
			generic[8] or panic("called get() on null")
		) != 9
	)?
}

test "map add captures receivers and arguments in written order" {
	var original = Map[Int, Int]()
	var visits = 0
	original.add(
		match present(1) {
			unused4 => {
				void unused4
				visits = 1
				1
			} null => 0
		},
		2,
	)
	expect_false(original[1] != 2 or visits != 1)?

	var key = 3
	original.add(
		key,
		match present(1) {
			unused3 => {
				void unused3
				key = 4
				5
			} null => 0
		}
	)
	expect_false(original[3] != 5 or original.contains(4))?

	var order = 0
	original.add(
		value: match present(1) {
			unused2 => {
				void unused2
				order = 1
				7
			} null => 0
		},
		key: match present(1) {
			unused1 => {
				void unused1
				expect_equal(order, 1)?
				order = 2
				6
			} null => 0
		}
	)
	expect_false(order != 2 or original[6] != 7)?
}

fn present[T](hold value &T) &T? {
	return value
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
