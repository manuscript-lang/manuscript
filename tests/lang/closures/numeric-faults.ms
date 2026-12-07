// conform: tags=closures,modules,mutation,numbers,stdlib-string,stdlib-testing,strings,testing,tier-stdlib,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/numeric-faults.ms
import expect_contains, expect_equal, expect_fault, expect_true from "@std/test/test.ms"

fn add(a, b Int) Int => return a + b

fn subtract(a, b Int) Int => return a - b

fn multiply(a, b Int) Int => return a * b

fn divide(a, b Int) Int => return a / b

fn remainder(a, b Int) Int => return a % b

fn negate(a Int) Int => return -a

fn flip(a Float) Float => return -a

test "add high overflows" {
	message := expect_fault(
		() => {
			_bad := add(a: 9223372036854775807, b: 1)
		}
	)?
	expect_contains(message, "Int overflow;")?
}

test "add low overflows" {
	message := expect_fault(
		() => {
			_bad := add(a: -9223372036854775808, b: -1)
		}
	)?
	expect_contains(message, "Int overflow;")?
}

test "subtract high overflows" {
	message := expect_fault(
		() => {
			_bad := subtract(a: 9223372036854775807, b: -1)
		}
	)?
	expect_contains(message, "Int overflow;")?
}

test "subtract low overflows" {
	message := expect_fault(
		() => {
			_bad := subtract(a: -9223372036854775808, b: 1)
		}
	)?
	expect_contains(message, "Int overflow;")?
}

test "multiply high overflows" {
	message := expect_fault(
		() => {
			_bad := multiply(a: 9223372036854775807, b: 2)
		}
	)?
	expect_contains(message, "Int overflow;")?
}

test "multiply minimum overflows" {
	message := expect_fault(
		() => {
			_bad := multiply(a: -9223372036854775808, b: -1)
		}
	)?
	expect_contains(message, "Int overflow;")?
}

test "divide minimum overflows" {
	message := expect_fault(
		() => {
			_bad := divide(a: -9223372036854775808, b: -1)
		}
	)?
	expect_contains(message, "division overflow;")?
}

test "divide by zero faults" {
	message := expect_fault(
		() => {
			_bad := divide(a: 1, b: 0)
		}
	)?
	expect_contains(message, "division by zero;")?
}

test "remainder by zero faults" {
	message := expect_fault(
		() => {
			_bad := remainder(a: 1, b: 0)
		}
	)?
	expect_contains(message, "remainder by zero;")?
}

test "negation" {
	expect_true(negate(a: 5) == -5)?
	expect_true(negate(a: -7) == 7)?
	expect_true(negate(a: 0) == 0)?
	expect_true(negate(a: 9223372036854775807) == -9223372036854775807)?
	expect_true(-9223372036854775808 == negate(a: 9223372036854775807) - 1)?
	expect_true(flip(a: 1.5) == -1.5)?
	expect_true(1.0 / flip(a: 0.0) < 0.0)?
	expect_true(1.0 / -0.0 < 0.0)?

	var count = -3
	count += 1
	expect_true(count == -2)?
}

test "negating the minimum overflows" {
	message := expect_fault(
		() => {
			_bad := negate(a: -9223372036854775808)
		}
	)?
	expect_contains(message, "Int overflow;")?
}
// expect-exit: 0
// expect-tests: passed=11 failed=0
