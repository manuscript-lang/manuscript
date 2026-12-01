// conform: tags=testing,numbers,tier-core
// conform: phase=test
import (
	panic from "@std/core.ms",
	bit_and, bit_or, bit_xor from "@std/math/math.ms",
	expect_equal from "@std/test/test.ms",
)

fn rolling_sum(code List[UInt32]) Int {
	var acc = 0
	for round in 0..5 {
		for word in code {
			acc = bit_and(acc + word.to_int() * 31 + round, 0xFFFF_FFFF)
		}
	}
	return acc
}

fn rolling_product(values List[Int]) Int {
	var acc = 0
	for value in values {
		acc = bit_and(acc * 31 + value, 0xFFFF_FFFF)
	}
	return acc
}

type Mixed {
	last, total Int
}

fn mixed_ops(count Int) Mixed {
	var acc = 0
	var total = 0

	for i in 0..count {
		acc = bit_and(bit_or(bit_xor(acc - i * 40503, i * 128), 3), 0xFFFF)
		total += acc
	}

	return Mixed(last: acc, total: total)
}

test "a sum masked to 32 bits wraps like 32-bit arithmetic" {
	var code = List[UInt32]()
	for i in 0..64 {
		code.append(
			bit_and(i * 2654435761, 0xFFFF_FFFF).to_uint32() or panic(
				"in range"
			)
		)
	}
	expect_equal(rolling_sum(code), 1117492512)?
}

test "a masked recurrence keeps large and negative inputs" {
	var values = List[Int]()

	for i in 0..50 {
		var sign = 1
		if i % 3 == 0 {
			sign = -4294967297
		}
		values.append((i * 1000003 - 500000) * sign)
	}

	expect_equal(rolling_product(values), 3883596507)?
}

test "masked values read as full integers after the mask" {
	result := mixed_ops(100)
	expect_equal(result.last, 50207)?
	expect_equal(result.total, 3233268)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
