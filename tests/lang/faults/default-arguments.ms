// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal, expect_false from "@std/test/test.ms"

type Cell {
	value Int
}

fn increment(value Int = 3) Int {
	return value + 1
}

fn combine(second Int, first Int = 2, third Int = first + second) Int {
	return first + second + third
}

fn identity[T](value T, fallback T = value) T {
	return fallback
}

fn ordered(
	seed Int,
	first Int = seed * 10 + 3,
	second Int = first * 10 + 4,
	third Int = 0,
) Int {
	return second * 10 + 5 + third
}

fn unit_default() Void {
	return
}

fn unit_value(value Void = unit_default()) Void {
	return value
}

fn optional(value Int? = 3) Int? {
	return value
}

fn fail() Int! {
	return error(Error("default failure"))
}

fn propagate(value Int = fail()?) Int! {
	return ok(value)
}

interface Add {
	fn add(value Int) Int
}

type Offset {
	value Int
}

fn Offset.add(value Int = self.value) Int {
	return self.value + value
}

interface Read[T] {
	fn read(value T) T
}

type Box[T Clonable] {
	value T
}

fn Box[T].read(value T = self.value.clone()) T {
	return value
}

test "omitted and explicit defaults" {
	expect_false(increment() != 4 or increment(7) != 8 or increment(value: 0) != 1)?
	(
		expect_false(
			combine(second: 5) != 14 or combine(
				third: 0,
				second: 5,
				first: 0,
			) != 5
		)?
	)
	expect_false(identity(value: 9) != 9 or identity(value: 9, fallback: 4) != 4)?
	expect_equal(unit_value(void), void)?
	expect_equal(unit_value(), void)?
	expect_false((optional(value: null) != null) or optional() != 3)?
	(
		expect_false(
			(
				propagate() != Result[Int, Error].error(
					Error("default failure")
				)
				or propagate(7) != Result[Int, Error].ok(7)
			)
		)?
	)
}

test "default evaluation order and repeated calls" {
	expect_equal(ordered(0), 345)?
	expect_equal(ordered(0, third: 1), 346)?
	expect_equal(ordered(0, second: 7), 75)?
	expect_equal(ordered(1, first: 2), 245)?
	expect_equal(ordered(0), 345)?
}

test "function values and captures" {
	copy := increment
	copied := copy
	expect_equal(copied(), 4)?

	typed fn(Int) Int := increment
	expect_equal(typed(2), 3)?

	offset := 5
	callback := fn(value Int = offset) {
		return value
	}
	expect_false(callback() != 5 or callback(0) != 0)?

	nested := fn(first Int = 6, second Int = first + 1) {
		return second
	}
	expect_equal(nested(), 7)?
}

test "implementation and bound method defaults" {
	offset := Offset(4)
	bound := offset.add
	expect_false(offset.add() != 8 or bound() != 8 or bound(0) != 4)?

	view Add := offset
	expect_equal(view.add(2), 6)?

	box := Box[String]("boxed")
	expect_equal(box.read(), "boxed")?
}
// expect-exit: 1
// expect-tests: passed=0 failed=0
