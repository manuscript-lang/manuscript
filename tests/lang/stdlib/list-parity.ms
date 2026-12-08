// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_false from "@std/test/test.ms",
)

test "List count calls the predicate once per element" {
	values := [1, 2, 3, 4]
	var seen List[Int] = []

	even := values.count(
		fn(value Int) Bool {
			seen.append(value)
			return value % 2 == 0
		}
	)

	expect_false(even != 2 or seen != values)?

	empty List[Int] := []
	expect_equal(empty.count(fn(value Int) Bool => true), 0)?
}

test "List insert mutates in place" {
	var values = [1, 3]
	values.insert(1, 2)
	expect_equal(values, [1, 2, 3])?
	values.append(4)
	expect_equal(values, [1, 2, 3, 4])?
	values.insert(0, 0)
	values.insert(5, 5)
	expect_equal(values, [0, 1, 2, 3, 4, 5])?
	values.insert(values.length() - 1, 9)
	expect_equal(values, [0, 1, 2, 3, 4, 9, 5])?
	values.insert(0, 8)
	expect_equal(values, [8, 0, 1, 2, 3, 4, 9, 5])?

	var empty List[String] = []
	empty.insert(0, "a")
	expect_equal(empty, ["a"])?
}

test "List pop removes and returns the last element" {
	var values = [1, 2, 3]
	last := values.pop()
	expect_false((last != 3 or values != [1, 2]))?
	values.pop()
	values.pop()
	expect_false((values.pop() != null) or not (values.is_empty()))?
}

type Box {
	value Int
}

test "List pop and distinct copy payloads" {
	shared := Box(1)
	var boxes = [shared.clone()]
	popped := boxes.pop()
	var item = (popped or panic("called get() on null")).clone()
	item.value = 2
	expect_false(shared.value != 1 or item.value != 2 or not boxes.is_empty())?

	nested := [1]
	lists := [nested.clone(), [1], [2]]
	unique := lists.distinct()
	var inner = unique[0].clone()
	inner.append(3)
	expect_false(unique.length() != 2 or nested != [1] or inner != [1, 3])?
}

test "List distinct keeps the first equal element in order" {
	values := [3, 1, 3, 2, 1]
	var unique = values.distinct()
	expect_false(unique != [3, 1, 2] or values != [3, 1, 3, 2, 1])?
	unique.append(4)
	expect_equal(values.length(), 5)?

	words := ["b", "a", "b"]
	expect_equal(words.distinct(), ["b", "a"])?

	empty List[Int] := []
	var copy = empty.distinct()
	copy.append(1)
	expect_false(not (empty.is_empty()))?
}

fn unique_count[T Equal & Clonable](values List[T]) Int {
	return values.distinct().length()
}

test "List parity operations support generic and bound use" {
	expect_equal(unique_count([1, 1, 2]), 2)?

	var values = [1, 2]
	insert := values.insert
	insert(2, 3)

	pop fn() Int? := values.pop
	popped := pop()
	count := values.count
	expect_false(popped != 3 or count(fn(value Int) Bool => value > 0) != 2)?
}

test "List distinct handles large Int and String lists" {
	var numbers List[Int] = []
	var words List[String] = []

	for index in 0..60000 {
		numbers.append(index % 30000)
		words.append(f"w{index % 20000}")
	}

	unique := numbers.distinct()
	expect_false(
		(
			unique.length() != 30000
			or unique.first() != 0
			or unique.last() != 29999
		)
	)?

	uniqueWords := words.distinct()
	expect_false(uniqueWords.length() != 20000 or uniqueWords[1] != "w1")?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
