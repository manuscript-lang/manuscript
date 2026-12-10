// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	parse_int from "@std/math/math.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

fn double(text &String) Int! {
	value := parse_int(text, 10)?
	return ok(value * 2)
}

fn label(text &String) String! {
	return ok(stringify(double(text)?))
}

fn stringify(value Int) String {
	return f"n={value}"
}

fn check_positive(value Int) Void! {
	if value < 0 { return error(Error("negative")) }
}

fn both(text &String) Int! {
	value := parse_int(text, 10)?
	check_positive(value)?
	return ok(value)
}

test "postfix ? propagates a failure" {
	expect_equal(double("21")?, 42)?
	expect_equal(label("4")?, "n=8")?
	expect_true(double("x").is_error())?
	expect_true(both("-1").is_error())?
	expect_equal(both("3")?, 3)?
}
// expect-exit: 0
// expect-tests: passed=1 failed=0
