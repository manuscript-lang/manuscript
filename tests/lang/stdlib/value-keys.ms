// conform: tags=testing,tier-stdlib,stdlib-bigint
// conform: phase=test
import (
	big_int_of_int from "@std/math/math.ms",
	expect_equal, expect_false, expect_true from "@std/test/test.ms",
)

type Inner {
	label String
	width Int8
}

type Key {
	name String
	inner Inner
	count Int
	note String?
}

enum Shape {
	Circle(radius Int)
	Label(text String, size Int)
	Empty
}

fn key(width Int8, move note String?) Key {
	return Key(name: "a", inner: Inner(label: "z", width: width), count: 3, note: note)
}

test "a record key matches by every field, nested ones included" {
	var map = Map[Key, Int]()
	map[key(2, "o")] = 7
	expect_equal(map.get_or(key(2, "o"), 0), 7)?
	expect_equal(map.get_or(key(3, "o"), 0), 0)?
	expect_equal(map.get_or(key(2, null), 0), 0)?
	expect_equal(key(2, "o").hash(), key(2, "o").hash())?
}

test "an enum key matches by case and payload" {
	var set = Set[Shape]()
	set.add(Shape.Label(text: "x", size: 2))
	set.add(Shape.Circle(radius: 1))
	set.add(Shape.Label(text: "x", size: 2))
	set.add(Shape.Empty)
	set.add(Shape.Empty)
	expect_equal(set.length(), 3)?
	expect_true(set.contains(Shape.Label(text: "x", size: 2)))?
	expect_false(set.contains(Shape.Label(text: "x", size: 3)))?
	expect_false(set.contains(Shape.Circle(radius: 2)))?
}

test "an optional key tells null from a value" {
	var map = Map[String?, Int]()
	map[null] = 1
	map["q"] = 2
	expect_equal(map.get_or(null, 0), 1)?
	expect_equal(map.get_or("q", 0), 2)?
	expect_equal(map.get_or("r", 0), 0)?
}

test "lists and maps of BigInt compare by value" {
	big := big_int_of_int(40).multiply(other: big_int_of_int(40))
	expect_true([big.clone()] == [big_int_of_int(1600)])?
	expect_false([big.clone()] == [big_int_of_int(1601)])?
	expect_true({"k": big.clone()} == {"k": big_int_of_int(1600)})?
}

// expect-exit: 0
// expect-tests: passed=4 failed=0
