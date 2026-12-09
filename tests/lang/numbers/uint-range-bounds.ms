// conform: tags=numbers,tier-core
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// Unsigned ranges keep their meaning near and above 2^63.
test "a range above 2^63 runs" {
	start UInt := 9223372036854775808
	var n UInt = 0
	for i in start..start + 3 {
		n += 1
	}
	expect_equal(n, 3)?
}

test "a range from the top word runs" {
	end UInt := 18446744073709551615
	var n UInt = 0
	for i in end - 2..end {
		n += 1
	}
	expect_equal(n, 2)?
}

test "a range with a start past its end is empty" {
	end UInt := 5
	var n UInt = 0
	for i in 9223372036854775810..end {
		n += 1
	}
	expect_equal(n, 0)?
}

test "a range ends early at a huge bound" {
	huge UInt := 18446744073709551615
	var seen UInt = 0

	for i in 0..huge {
		seen = i
		if i == 3 { break }
	}

	expect_equal(seen, 3)?
}

test "a range crossing 2^63 from just below it runs every step" {
	start UInt := 9223372036854775806
	var n UInt = 0
	for i in start..start + 3 {
		n += i - start + 1
	}
	expect_equal(n, 6)?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
