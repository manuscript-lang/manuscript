// conform: tags=maps,closures,tier-core,testing
// conform: phase=test
import expect_equal from "@std/test/test.ms"

fn add_one(x Int) Int => x + 1

fn double(x Int) Int => x * 2

// A function is a two-word value: the map's entries must be laid out for 16 bytes, the
// same stride the inline lookup uses, or a lookup after the first entry misses.
test "function values in a String-keyed map are found by key" {
	by_name := {"add": add_one, "double": double}
	expect_equal(by_name["double"](3), 6)?
	expect_equal(by_name["add"](3), 4)?
}

test "function values in an Int-keyed map are found by key" {
	by_id := {1: add_one, 2: double, 3: fn(x Int) Int => x - 1}
	expect_equal(by_id[3](10), 9)?
	expect_equal(by_id[2](10), 20)?
	expect_equal(by_id[1](10), 11)?
}
