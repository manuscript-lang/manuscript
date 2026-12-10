// conform: tags=testing,numbers,tier-core
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal from "@std/test/test.ms",
)

fn byte_sum(values &List[UInt8]) Int {
	var total = 0
	var i UInt = 0

	while i < values.length() {
		total += values[i].to_int()
		i += 1
	}

	return total
}

fn signed_sum(values &List[Int8]) Int {
	var total = 0
	var i UInt = 0

	while i < values.length() {
		total += values[i].to_int()
		i += 1
	}

	return total
}

test "a sum of bytes is the exact total" {
	var values = List[UInt8]()
	var i UInt = 0

	while i < 1000 {
		values.append((i % 256).to_uint8() or panic("called get() on null"))
		i += 1
	}

	expect_equal(byte_sum(values), 124716)?
}

test "a sum of signed bytes goes negative without a fault" {
	var values = List[Int8]()
	var i UInt = 0

	while i < 300 {
		values.append((-100).to_int8() or panic("called get() on null"))
		i += 1
	}

	expect_equal(signed_sum(values), -30000)?
}
// expect-exit: 0
// expect-tests: passed=2 failed=0
