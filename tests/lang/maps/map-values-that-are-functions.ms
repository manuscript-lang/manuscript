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

// Nullable and function values both go through the runtime's table layout, so
// each needs a descriptor with its true size (and its drop when it owns something).
test "nullable values keep their size in a map" {
	var counts = Map[String, Int?]()
	counts["a"] = 1
	counts["b"] = null
	counts["c"] = 3
	expect_equal(counts["c"] or 0, 3)?
	expect_equal(counts["b"] or -1, -1)?
	expect_equal(counts["a"] or 0, 1)?
}

test "owning nullable values are found and dropped" {
	var names = Map[String, String?]()
	names["x"] = "one"
	names["y"] = null
	names["z"] = "three"
	expect_equal(names["z"] or "", "three")?
	expect_equal(names["y"] or "none", "none")?
	expect_equal(names["x"] or "", "one")?
}
