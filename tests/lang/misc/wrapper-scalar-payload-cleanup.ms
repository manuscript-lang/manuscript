// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	Closeable from "@std/core.ms",
	expect_contains, expect_equal, expect_fault from "@std/test/test.ms",
)

type Marker {
	id Int
}

fn move Marker.close() Void! => error(Error("scalar wrapper payload closed"))

fn present() Marker? => Marker(1)

fn success() Marker! => ok(Marker(2))

fn optional_cause() Void {
	_kept := ok_or(present(), Error("absent"))
}

fn optional_callback() Void {
	_kept := ok_or(present(), Error("absent"))
}

fn result_error_map() Void {
	_kept := success().map_error(cause => Error("mapped", kind: cause.kind))
}

fn result_optional() Void {
	_kept := success().to_optional()
}

fn transformed_map() Void {
	void success().map(item => item.id)
}

// The callback returns a Result, so the failed close of its input becomes that Result's error.
fn transformed_then() Int! => success().and_then(item => ok(item.id))

test "scalar retained wrapper branches retain their cleanup duty" {
	expect_contains(expect_fault(optional_cause)?, "resource could not be closed")?
	(expect_contains(expect_fault(optional_callback)?, "resource could not be closed")?)
	expect_contains(expect_fault(result_error_map)?, "resource could not be closed")?
	expect_contains(expect_fault(result_optional)?, "resource could not be closed")?
}

test "direct transforming callbacks close their owned scalar input" {
	expect_contains(expect_fault(transformed_map)?, "resource could not be closed")?
	expect_equal(transformed_then().err().message, "scalar wrapper payload closed")?
}

fn optional_or_else() Void {
	_kept := present() or null
}

fn result_or_else() Void {
	_kept := success().or_else(cause => error(cause))
}

test "scalar or_else success branches retain their cleanup duty" {
	expect_contains(expect_fault(optional_or_else)?, "resource could not be closed")?
	expect_contains(expect_fault(result_or_else)?, "resource could not be closed")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
