// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_contains, expect_equal, expect_fault from "@std/test/test.ms"

fn identity[T](hold value T) &T => return value

fn bounded_sum() Int {
	var sum = 0
	var i = 0

	while i < 1000 {
		sum += identity[Int](i)
		i += 1
	}

	return sum
}

fn descending_sum() Int {
	var sum = 0
	var i = -1

	while i > -1000 {
		sum += i
		i -= 1
	}

	return sum
}

fn prefix_overflow() Int {
	var sum = 1
	var i = 0

	while i < 1 {
		sum += 9223372036854775807
		sum -= 9223372036854775807
		i += 1
	}

	return sum
}

fn peer_overflow() Int {
	var sum = 9223372036854775807
	var peer = 0
	var i = 0

	while i < 2 {
		sum += peer
		peer += 1
		i += 1
	}

	return sum
}

fn after_step_overflow() Int {
	var sum = 9223372036854775807
	var i = 0

	while i < 1 {
		i += 1
		sum += i
	}

	return sum
}

fn optional_overflow(flag Bool) Int {
	var sum = 9223372036854775807
	var i = 0

	while i < 1 {
		if flag {
			sum += 1
		}
		i += 1
	}

	return sum
}

fn descending_overflow() Int {
	var sum = -9223372036854775808
	var i = 0

	while i > -1 {
		sum -= 1
		i -= 1
	}

	return sum
}

fn expression_overflow() Int {
	var sum = 0
	var i = 0

	while i < 1 {
		value := match present(1) {
			n => {
				sum = 9223372036854775807
				n
			}
			null => 0
		}

		sum += value
		i += 1
	}

	return sum
}

fn extreme_endpoints() Int {
	var sum = 9223372036854775803
	var i = 9223372036854775805

	while i < 9223372036854775807 {
		sum += 1
		i += 1
	}

	return sum
}

test "bounded scalar sums preserve values" {
	expect_equal(bounded_sum(), 499500)?
	expect_equal(descending_sum(), -499500)?
	expect_equal(extreme_endpoints(), 9223372036854775805)?
	expect_equal(optional_overflow(flag: false), 9223372036854775807)?
}

test "intermediate carry updates still fault" {
	(
		expect_contains(
			expect_fault(() => _ignored := prefix_overflow())?,
			"Int overflow;",
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := peer_overflow())?,
			"Int overflow;",
		)?
	)
}

test "counter phases and optional updates still fault" {
	(
		expect_contains(
			expect_fault(() => _ignored := after_step_overflow())?,
			"Int overflow;",
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := optional_overflow(flag: true))?,
			"Int overflow;",
		)?
	)
	(
		expect_contains(
			expect_fault(() => _ignored := descending_overflow())?,
			"Int overflow;",
		)?
	)
}

test "statement expression writes discard scalar bounds" {
	(
		expect_contains(
			expect_fault(() => _ignored := expression_overflow())?,
			"Int overflow;",
		)?
	)
}

fn product_sum() Int {
	var sum = 0
	var i = -100

	while i < 101 {
		sum += i * 2
		i += 1
	}

	return sum
}

fn zero_effect(var visits List[Int]) Int {
	visits.append(1)
	return 9223372036854775807
}

test "bounded multiplication keeps its operator and operand effects" {
	left := -12
	expect_equal(left * -7, 84)?
	expect_equal(product_sum(), 0)?

	var visits List[Int] = []
	expect_equal(zero_effect(visits) * 0, 0)?
	expect_equal(visits, [1])?
}

fn present[T](hold value T) &T? {
	return value
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
