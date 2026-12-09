// conform: tags=testing,tier-stdlib
// conform: phase=test
import expect_equal from "@std/test/test.ms"

// A function that relays the error of a borrowed Result copies it with `.clone()`: the
// argument stays with its owner and the result is owned.
fn grow(value String!String) String!String {
	output := value.clone()?
	return ok(output + "x")
}

fn heap(label String, n Int) String {
	return f"{label}-a-string-long-enough-to-live-on-the-heap-{n}-aaaaaaaaaaaaaaaaaaaaaaaaaaaa"
}

fn by_match(value String!String) UInt {
	match grow(value) {
		ok(text) => return text.length()
		error(cause) => return cause.length()
	}
}

fn by_binding(value String!String) UInt {
	result := grow(value)

	match result {
		ok(text) => return text.length()
		error(cause) => return cause.length()
	}
}

fn relay(value String!String) String!String {
	text := grow(value)?
	return ok(text + "y")
}

fn pass_on(value String!String) String!String {
	text := grow(value)?
	return ok(text)
}

fn describe(value String!String) String {
	return f"{grow(value)}"
}

test "a borrowing result reads and drops only the cases it owns" {
	good String!String := ok(heap("ok", 1))
	bad String!String := error(heap("bad", 2))
	expect_equal(by_match(good), heap("ok", 1).length() + 1)?
	expect_equal(by_match(bad), heap("bad", 2).length())?
	expect_equal(by_binding(good), heap("ok", 1).length() + 1)?
	expect_equal(by_binding(bad), heap("bad", 2).length())?
}

test "try relays a borrowed error and takes an owned ok payload" {
	good String!String := ok(heap("ok", 3))
	bad String!String := error(heap("bad", 4))
	expect_equal(relay(good).get(), heap("ok", 3) + "xy")?
	expect_equal(relay(bad).err(), heap("bad", 4))?
	expect_equal(pass_on(good).get(), heap("ok", 3) + "x")?
	expect_equal(pass_on(bad).err(), heap("bad", 4))?
}

test "a borrowing result is passed to a reader as an ordinary Result" {
	bad String!String := error(heap("bad", 5))
	expect_equal(describe(bad), f"error({heap("bad", 5)})")?
}
// expect-exit: 0
// expect-tests: passed=3 failed=0
