// conform: tags=alternatives,generics,optional,strings,testing,tier-core,try-result
// conform: phase=test
// conform: origin=tests/e2e/testdata/accept/result-error-values.ms
import (
	panic from "@std/core.ms",
	expect_contains,
	expect_equal,
	expect_error,
	expect_ok,
	expect_true from "@std/test/test.ms",
)

enum ValidationError {
	BelowMinimum(actual, minimum UInt)
}

fn checked(value UInt) UInt!ValidationError {
	if value < 10 { return error(BelowMinimum(value, 10)) }
	return ok(value)
}

fn relay[T Clonable, E Clonable](outcome T!E) T!E {
	value := outcome.clone()?
	return ok(value)
}

fn actual(cause ValidationError) UInt {
	match cause {
		BelowMinimum(value, _) => return value
	}
}

fn optional_result(value UInt!String?) UInt {
	return (value or panic("called get() on null")).clone().get_or(0)
}

test "optional Result arguments supply constructor type context" {
	expect_equal(optional_result(ok(4)), 4)?
}

test "optional failure payloads collapse nested absence" {
	absent UInt?? := null
	expect_true(absent == null)?

	inner UInt? := null
	present UInt?? := inner
	expect_true(present == null)?

	failure Result[UInt, String?] := error(null)
	expect_true(failure.is_error())?
	expect_true(failure.err() == null)?
}

test "named failures propagate without a reporting implementation" {
	cause := expect_error(relay(checked(3)))?
	expect_equal(actual(cause), 3)?

	value := expect_ok(relay(checked(12)))?
	expect_equal(value, 12)?
}

test "primitive failures work with contextual constructors and assertion aliases" {
	text UInt!String := error("missing")
	message := expect_error(relay(text))?
	expect_equal(message, "missing")?

	number String!UInt := error(7)
	code := expect_error(relay(number))?
	expect_equal(code, 7)?

	success := expect_ok(Result[UInt, String].ok(4))?
	expect_equal(success, 4)?
}

test "Result transforms preserve primitive errors and map to named cases" {
	failure UInt!String := error("missing")
	expect_equal(failure.clone().map(value => value + 1).err(), "missing")?

	var calls = 0

	mapped := failure.clone().map_error(
		message => {
			calls += 1
			return BelowMinimum(message.length(), 10)
		}
	)

	expect_equal(actual(mapped.err()), 7)?
	expect_equal(calls, 1)?

	success UInt!String := ok(4)
	(
		expect_equal(
			success.clone().map_error(
				message => {
					calls += 1
					return 9
				}
			).get(),
			4,
		)?
	)
	expect_equal(calls, 1)?

	chained := success.and_then(value => Result[String, String].ok(value.to_string()))
	expect_equal(chained.get(), "4")?

	recovered := failure.clone().or_else(
		message => Result[UInt, String].ok(message.length())
	)
	expect_equal(recovered.get(), 7)?
	expect_equal(failure.get_or_else(message => message.length()), 7)?
}

test "assertion failures can describe values without a reporting implementation" {
	expect_contains(expect_ok(checked(3)).err().message, "BelowMinimum")?
	(
		expect_contains(
			expect_ok(Result[UInt, String].error("missing")).err().message, "missing"
		)?
	)
	(
		expect_contains(
			expect_error(Result[UInt, UInt].ok(4)).err().message, "expected error"
		)?
	)
	(
		expect_contains(
			expect_error(Result[UInt, String].ok(4)).err().message, "expected error"
		)?
	)
}

test "nullable adapters accept primitive errors" {
	present UInt? := 4
	missing UInt? := null
	expect_equal(ok_or(missing, "absent").err(), "absent")?
	expect_equal(ok_or(present, 9).get(), 4)?
}
// expect-exit: 0
// expect-tests: passed=7 failed=0
