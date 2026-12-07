import (
	expect_equal from "@std/test/test.ms",

	json_compact, json_pretty from "./json_out.ms",
)

type Note {
	text String
	items List[String]
}

// The C commands escape `<`, `>` and `&` as `\uXXXX`; the stdlib encoder writes them as
// is.
test "escapes the characters the C commands escape" {
	note := Note("a<b>&\"c\"\n", [])
	expect_equal(
		json_compact(note)?,
		"{\"text\":\"a\\u003cb\\u003e\\u0026\\\"c\\\"\\n\",\"items\":[]}",
	)?
}

test "indents by two spaces and keeps empty lists on one line" {
	expect_equal(
		json_pretty(Note("x", ["y"]))?,
		"{\n  \"text\": \"x\",\n  \"items\": [\n    \"y\"\n  ]\n}",
	)?
}
