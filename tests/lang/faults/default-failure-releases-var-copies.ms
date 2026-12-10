// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn failed_value() UInt! {
	return error(Error("expected-default-error"))
}

fn stopped(var values &List[Int], extra UInt = failed_value()?) UInt! {
	return ok(values.length() + extra)
}

fn call_default() UInt! {
	var values = [1]
	return stopped(values)
}

test "a failed default releases its earlier var copy" {
	expect_equal(call_default().is_error(), true)?
}

fn default_count(values &List[Int]) UInt! {
	if values.length() > 1 { return error(Error("default-error")) }
	return ok(values.length())
}

fn recursive(var values &List[Int], remaining UInt = default_count(values)?) UInt! {
	if remaining == 0 { return ok(values.length()) }

	values.append(2)
	return recursive(values)
}

fn invoke() UInt! {
	var values = [1]
	return recursive(values, 1)
}

test "recursive omitted default retains caller var binding" {
	expect_equal(invoke().is_error(), true)?
}

fn grow(var values &List[Int]) UInt {
	values.append(9)
	return values.length()
}

fn changed(var values &List[Int], extra UInt = grow(values)) UInt {
	return values.length() * 10 + extra
}

test "a default that changes an earlier var keeps its change" {
	var values = [1]
	expect_equal(changed(values), 22)?
	expect_equal(values.length(), 2)?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
