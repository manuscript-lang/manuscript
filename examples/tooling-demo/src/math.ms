import expect_equal from "@std/test/test.ms"

// Sum three integer values with explicit named arguments.
export fn total(first, second, third UInt) UInt {
	return first + second + third
}

// Work long enough to produce visible CPU samples.
export fn compute(iterations Int) Int {
	var index = 0
	var result = 0

	while index < iterations {
		result += index % 7
		index += 1
	}

	return result
}

test "named arguments" {
	expect_equal(total(first: 10, second: 20, third: 30), expected: 60)?
}
