// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	panic from "@std/core.ms",
	expect_equal, expect_false from "@std/test/test.ms",
)

type Counter {
	calls UInt
}

type Wrapped {
	inner String
}

fn Wrapped.message() String => f"wrapped {self.inner}"

fn tick(var counter Counter) UInt {
	counter.calls += 1
	return 7
}

fn widen(cause Error) Wrapped => Wrapped(cause.message.clone())

fn parse(ok_value Bool) UInt! {
	if ok_value { return ok(5) }
	return error(Error("bad"))
}

fn convert(ok_value Bool) UInt!Wrapped {
	value := parse(ok_value).map_error(widen)?
	return ok(value + 1)
}

fn unexpected_int() UInt => panic("closure must not run")

fn unexpected_optional() UInt? => panic("closure must not run")

fn unexpected_recover(cause Error) UInt! {
	return panic("closure must not run")
}

fn unexpected_text(cause Error) UInt => panic("closure must not run")

fn unexpected_widen(cause Error) Wrapped => panic("closure must not run")

test "nullable get_or_else returns the payload and is lazy" {
	present UInt? := 0
	missing UInt? := null
	var counter = Counter(0)
	expect_equal(present or unexpected_int(), 0)?
	expect_equal(missing or tick(counter), 7)?
	expect_equal(counter.calls, 1)?

	flag Bool? := false
	expect_false(flag or true)?
}

test "nullable or_else keeps the wrapper and is lazy" {
	present UInt? := 0
	missing UInt? := null
	expect_equal(present or unexpected_optional(), 0)?
	expect_equal(missing or 4, 4)?
	expect_equal(missing or null, null)?
}

test "Result get_or_else returns the payload and receives the error" {
	success UInt! := ok(0)
	failure UInt! := error(Error("failed"))
	expect_equal(success.get_or_else(unexpected_text), 0)?
	expect_equal(failure.get_or_else(cause => cause.message.scalar_length()), 6)?
}

test "Result or_else keeps the wrapper and is lazy" {
	success UInt! := ok(1)
	failure UInt! := error(Error("failed"))
	expect_equal(success.clone().or_else(unexpected_recover), success)?
	expect_equal(failure.clone().or_else(cause => ok(9)), ok(9))?

	still UInt! := failure.or_else(cause => error(Error("again")))
	expect_equal(still.err().message, "again")?
}

test "Result map_error converts the error type and feeds try" {
	success UInt! := ok(3)
	failure UInt! := error(Error("bad"))
	expect_equal(success.map_error(unexpected_widen).get(), 3)?
	expect_equal(failure.map_error(widen).err().inner, "bad")?
	expect_equal(convert(true).get(), 6)?
	expect_equal(convert(false).err().message(), "wrapped bad")?
}

test "map and and_then on both types keep their meaning" {
	success UInt! := ok(2)
	expect_equal(success.clone().map(n => n + 1).get(), 3)?
	expect_equal(success.and_then(n => ok(n * 2)).get(), 4)?
}
// expect-exit: 0
// expect-tests: passed=6 failed=0
