// conform: tags=testing,tier-io
// conform: phase=test
import (
	seeded from "@std/random.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

test "seeded distributions repeat for equal seeds" {
	var left = seeded(7)
	var right = seeded(7)
	expect_equal(left.normal(), right.normal())?
	expect_equal(left.exponential(), right.exponential())?
	expect_equal(left.permutation(10), right.permutation(10))?
}

test "normal samples centre on zero with unit spread" {
	var rng = seeded(1)
	var sum = 0.0
	var squares = 0.0

	for ignored in 0..20000 {
		value := rng.normal()
		sum += value
		squares += value * value
	}

	expect_true(sum / 20000.0 > -0.05 and sum / 20000.0 < 0.05)?
	expect_true(squares / 20000.0 > 0.95 and squares / 20000.0 < 1.05)?
}

test "exponential samples are non-negative with mean one" {
	var rng = seeded(2)
	var sum = 0.0

	for ignored in 0..20000 {
		value := rng.exponential()
		expect_true(value >= 0.0)?
		sum += value
	}

	expect_true(sum / 20000.0 > 0.95 and sum / 20000.0 < 1.05)?
}

test "permutation contains each index once" {
	var rng = seeded(3)
	order := rng.permutation(50)
	var expected List[UInt] = []
	index_end UInt := 50
	for index in 0..index_end {
		expected.append(index)
	}
	expect_equal(order.length(), 50)?
	expect_equal(order.sorted(), expected)?
	expect_equal(rng.permutation(0).length(), 0)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
