// conform: tags=testing,tier-stdlib
// conform: phase=test
import (
	expect_close,
	expect_contains,
	expect_equal,
	expect_error,
	expect_false,
	expect_fault,
	expect_not_equal,
	expect_null,
	expect_ok,
	expect_true,
	expect_value,
	fail
) from "@std/test/test.ms"

fn identity[T](hold value &T) &T {
	return value
}

test "testing assertions" {
	expect_true(true)?
	expect_false(false)?
	expect_equal(identity(3), 3)?
	expect_equal("hello", "hello")?
	expect_equal([1, 2], [1, 2])?
	expect_not_equal(1, 2)?
	expect_close(1.01, 1.0, 0.02)?
	expect_contains("Manuscript", "script")?

	present Int? := 7
	absent Int? := null
	expect_equal((expect_value(present)?), 7)?
	expect_null(absent)?

	success Int! := ok(9)
	failure Int! := error(Error("bad"))
	expect_equal((expect_ok(success.clone())?), 9)?
	expect_equal((expect_error(failure)?), Error("bad"))?

	mismatch := expect_equal(1, 2)
	mismatch_cause := (expect_error(mismatch)?)
	expect_contains(mismatch_cause.message, "expected 2, got 1")?

	quiet := expect_fault(() => void)
	quiet_cause := (expect_error(quiet)?)
	expect_contains(quiet_cause.message, "returned normally")?
}

test "failure helpers return errors" {
	failed := fail("custom failure")
	failed_cause := (expect_error(failed)?)
	expect_contains(failed_cause.message, "custom failure")?
}

type Key {
	id Int
	label String
}

fn Key.equals(other &Key) Bool {
	return self.id == other.id
}

test "assertions preserve domain equality" {
	expect_equal(Key(id: 1, label: "first"), Key(id: 1, label: "second"))?
	expect_not_equal(Key(id: 1, label: "first"), Key(id: 2, label: "first"))?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
