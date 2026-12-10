// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	sqrt from "@std/math/math.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

fn increment(value Int) Int {
	return value + 1
}

fn identity[T](hold value &T) &T {
	return value
}

fn sum(values &List[Int]) Int {
	var total = 0
	for value in values {
		total += value
	}
	return total
}

fn apply(transform fn(Int) Int) Int {
	return transform(4)
}

fn select() fn(Int) Int {
	return increment
}

fn subtract(amount, deduction Int) Int {
	return amount - deduction
}

interface Increment {
	fn apply(value Int) Int
}

type Offset {
	delta Int
}

fn Offset.apply(value Int) Int {
	return value + self.delta
}

type Counter {
	value Int
}

fn next(var state &Counter) Int {
	value := state.value
	state.value = value + 1
	return value
}

fn prepare_receiver(var state &Counter) Offset! {
	expect_equal(next(state), 0)?
	return ok(Offset(2))
}

fn prepare_function(var state &Counter) (fn(Int) Int)! {
	expect_equal(next(state), 4)?
	return ok(increment)
}

fn absent(value Int?) Bool {
	missing Int? := null
	return value == missing
}

test "optional labels on single-parameter functions" {
	expect_equal(increment(3), increment(value: 3))?

	multiline := increment(3)
	expect_equal(multiline, 4)?
	expect_equal(identity(7), 7)?
	expect_equal(identity[Int](7), 7)?
	expect_true(identity(true))?
	expect_equal(identity(void), void)?
	expect_true(absent(null))?
	expect_equal(f"{increment(3)}", "4")?
	expect_equal(select()(5), 6)?

	specialized := identity[Int]
	expect_equal(specialized(8), 8)?

	closure := fn(value Int) {
		return value * 2
	}
	expect_equal(closure(3), 6)?
	expect_equal(apply(closure), 8)?

	result := apply(value => return value + 2)
	expect_equal(result, 6)?
	expect_equal(subtract(deduction: increment(1), amount: increment(8)), 7)?
}

test "optional labels on methods and native functions" {
	offset := Offset(3)
	expect_equal(offset.apply(4), 7)?

	view Increment := offset
	expect_equal(view.apply(4), 7)?

	method := view.apply
	expect_equal(method(5), 8)?
	expect_equal(sqrt(9.0), 3.0)?

	native := sqrt
	expect_equal(native(16.0), 4.0)?
	expect_equal(sum([]), 0)?
	expect_equal(sum([1, 2, 3]), 6)?

	var chain_1 = ([1, 2, 3])
	chain_1.reverse()
	expect_equal(chain_1, [3, 2, 1])?

	var chain_2 = [1, 2]
	chain_2.append(3)
	expect_equal(chain_2, [1, 2, 3])?

	lookup := [4, 5].get_or
	expect_equal(lookup(1, 0), 5)?
	expect_equal([4, 5][0], 4)?
}

test "omitted labels preserve evaluation order" {
	var state = Counter(value: 0)
	expect_equal((prepare_receiver(state)?).apply(next(state)), 3)?
	expect_equal(state.value, 2)?
	expect_equal(subtract(deduction: next(state), amount: next(state)), 1)?
	expect_equal(state.value, 4)?
	expect_equal((prepare_function(state)?)(next(state)), 6)?
	expect_equal(state.value, 6)?
	expect_equal(sum([next(state), next(state)]), 13)?
	expect_equal(state.value, 8)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
