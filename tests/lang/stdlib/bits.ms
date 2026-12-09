// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	count_ones,
	leading_zeros,
	rotate_left,
	rotate_right,
	trailing_zeros,
	wrapping_add,
	wrapping_multiply,
	wrapping_subtract from "@std/math/bits.ms",
	max_int, min_int from "@std/math/math.ms",
	expect_equal, expect_fault from "@std/test/test.ms",
)

fn shift_negative() Void {
	_value := 1 >> (-1)
	return
}

test "bitwise operators follow two's complement" {
	expect_equal(12 & 10, 8)?
	expect_equal(12 | 10, 14)?
	expect_equal(12 ^ 10, 6)?
	expect_equal(~0, -1)?
	expect_equal(~5, -6)?
}

test "shifts distinguish arithmetic from logical" {
	expect_equal(1 << 10, 1024)?
	expect_equal((-8) >> 1, -4)?
	expect_equal((-1) >>> 63, 1)?
	expect_equal(8 >>> 2, 2)?
	expect_equal((-1) >>> 0, -1)?
	expect_equal((-1) >>> 1, max_int)?
	expect_equal(min_int >>> 63, 1)?
	expect_equal((-16) >>> 4, 1152921504606846975)?
}

test "shift counts of 64 or more shift every bit out, a negative count faults" {
	expect_equal(1 << 64, 0)?
	expect_equal((-1) << 9223372036854775807, 0)?
	expect_equal(5 >> 64, 0)?
	expect_equal((-5) >> 64, -1)?
	expect_equal(min_int >> 1000, -1)?
	expect_equal((-1) >>> 64, 0)?
	expect_equal(1 << 63, min_int)?

	_negative := expect_fault(shift_negative)?
}

test "rotation and bit counts" {
	expect_equal(rotate_left(1, 64), 1)?
	expect_equal(rotate_left(1, 1), 2)?
	expect_equal(rotate_right(1, 1), min_int)?
	expect_equal(count_ones(255), 8)?
	expect_equal(count_ones(-1), 64)?
	expect_equal(leading_zeros(1), 63)?
	expect_equal(leading_zeros(0), 64)?
	expect_equal(trailing_zeros(8), 3)?
	expect_equal(trailing_zeros(0), 64)?
}

test "rotation counts reduce modulo 64 for runtime counts" {
	var count = 0

	while count < 200 {
		reduced := (count + 64) % 64
		expect_equal(rotate_left(min_int + 5, count), rotate_left(min_int + 5, reduced))?
		expect_equal(
			rotate_right(min_int + 5, count), rotate_right(min_int + 5, reduced)
		)?
		expect_equal(
			rotate_left(min_int + 5, 0 - count), rotate_right(min_int + 5, reduced)
		)?
		expect_equal(
			rotate_right(min_int + 5, 0 - count), rotate_left(min_int + 5, reduced)
		)?
		count += 1
	}

	expect_equal(rotate_left(min_int + 5, 1), 11)?
}

test "wrapping arithmetic never faults" {
	expect_equal(wrapping_add(max_int, 1), min_int)?
	expect_equal(wrapping_subtract(min_int, 1), max_int)?
	expect_equal(wrapping_multiply(max_int, 2), -2)?
	expect_equal(wrapping_multiply(min_int, 3), min_int)?
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
