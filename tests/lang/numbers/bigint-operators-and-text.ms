// conform: tags=numbers,tier-stdlib
// conform: phase=test
// BigInt takes the operators + - * / % and unary -, compares by value, and formats as
// its digits.
import (
	BigInt, big_int_of_int from "@std/math/math.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

test "arithmetic and comparison" {
	a := big_int_of_int(5)
	b := a + big_int_of_int(3)
	expect_equal(f"{b} {-a} {b / a} {b % a}", "8 -5 1 3")?
	expect_true(a < b and b == big_int_of_int(8) and b != a)?
}
