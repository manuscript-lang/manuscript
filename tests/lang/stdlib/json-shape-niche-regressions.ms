// conform: tags=testing
// conform: phase=test
import (
	JsonOptions, parse, stringify from "@std/data/json.ms",
	expect_equal, expect_error, expect_ok, expect_true from "@std/test/test.ms",
)

type OptStrRecord {
	user String?
}

type Pair {
	a, b Int
}

type Inner {
	x Int
}

enum OptStrEnum {
	A(s String?)
}

enum Choice {
	Pair(a Int?, b Int)
	Wrap(inner Inner)
}

test "JSON parse decodes null and absent String? fields as null" {
	v := expect_ok(parse[String?]("null"))?
	expect_true(v == null)?

	xs := expect_ok(parse[List[String?]]("[null, \"\", \"ok\"]"))?
	expect_equal(xs.length(), 3)?
	expect_true(xs[0] == null)?
	expect_equal(xs[1] or "MISSING", "")?
	expect_equal(xs[2] or "MISSING", "ok")?

	p := expect_ok(parse[OptStrRecord]("{\"user\":null}"))?
	expect_true(p.user == null)?

	absent := expect_ok(parse[OptStrRecord]("{}"))?
	expect_true(absent.user == null)?

	e := expect_ok(parse[OptStrEnum]("{\"A\":{}}"))?

	match e {
		OptStrEnum.A(s) => expect_true(s == null)?
	}
}

test "JSON stringify and shape formatting preserve Some empty String?" {
	empty String? := ""
	expect_equal(expect_ok(stringify(empty))?, "\"\"")?

	none_str String? := null
	expect_equal(expect_ok(stringify(none_str))?, "null")?

	rec := OptStrRecord(user: "")
	expect_equal(expect_ok(stringify(rec))?, "{\"user\":\"\"}")?
	expect_equal(f"{rec}", "OptStrRecord(user: some(\"\"))")?

	none_rec := OptStrRecord(user: null)
	expect_equal(f"{none_rec}", "OptStrRecord(user: null)")?

	list List[String?] := ["", null, "hi"]
	expect_equal(expect_ok(stringify(list))?, "[\"\",null,\"hi\"]")?
}

test "JSON parse rejects trailing bytes after root record or optional without aborting" {
	void expect_error(parse[Pair]("{\"a\": 1, \"b\": 2} trailing"))?
	void expect_error(parse[Int?]("1 trailing"))?
	void expect_error(parse[Int?]("nullfoo"))?
	void expect_error(parse[String?]("\"ok\" trailing"))?
}

test "JSON enum decode cleanup handles composite and optional payload failures" {
	void expect_error(parse[Choice]("{\"Pair\":{\"a\":1,\"b\":\"bad\"}}"))?
	void expect_error(
		parse[Choice](
			"{\"Wrap\":{\"inner\":{\"x\":1},\"extra\":2}}",
			JsonOptions(ignore_unknown_fields: false)
		)
	)?
}
// expect-exit: 0
// expect-tests: passed=4 failed=0
