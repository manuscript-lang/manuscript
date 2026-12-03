// conform: tags=records,try-result,tier-core
// conform: phase=test
import (
	parse_int from "@std/math/math.ms",
	expect_equal, expect_true from "@std/test/test.ms",
)

// Maps compare by contents, so records and results that hold one compare by value.

type Tagged {
	name String
	labels Map[String, String] = Map[String, String]()
}

fn fail(text String) Int! {
	return error(Error(text.clone(), kind: "EBAD", details: {"at": "here"}))
}

test "a map compares by contents, whatever its order" {
	left := {"a": "1", "b": "2"}
	expect_true(left == {"b": "2", "a": "1"})?
	expect_true(left != {"a": "1"})?
	expect_true(left != {"a": "1", "b": "3"})?
	expect_true(left != {"a": "1", "c": "2"})?
}

test "a set compares by contents, whatever its order" {
	var left = Set[Int]()
	left.add(1)
	left.add(2)
	var same = Set[Int]()
	same.add(2)
	same.add(1)
	var other = Set[Int]()
	other.add(1)
	expect_true(left == same)?
	expect_true(left != other)?
}

test "a record holding a map compares the map" {
	expect_true(Tagged("x", {"k": "v"}) == Tagged("x", {"k": "v"}))?
	expect_true(Tagged("x", {"k": "v"}) != Tagged("x", {"k": "w"}))?
}

test "results hold errors that compare by message, kind and details" {
	expect_equal(fail("one"), fail("one"))?
	expect_true(fail("one") != fail("two"))?

	fine Int! := ok(1)
	expect_true(fail("one") != fine)?
}

test "a failed native names its subject in the message" {
	failed := parse_int("+", 10)
	expect_equal(failed.err().message, "number: invalid data")?
	expect_equal(failed.err().kind, "EBADMSG")?
}
// expect-exit: 0
// expect-tests: passed=5 failed=0
