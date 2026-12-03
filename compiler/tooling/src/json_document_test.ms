import (
	expect_equal from "@std/test/test.ms",

	JsonPos, render from "./json_document.ms",
)

// Command documents carry source text, so `render` escapes `<`, `>` and `&` like the C
// commands do.
test "render escapes the HTML characters in a document" {
	text := render(JsonPos("a<b>&c.ms", 1, 2, 3))
	expect_equal(
		text,
		"{\n  \"file\": \"a\\u003cb\\u003e\\u0026c.ms\",\n  \"line\": 1,\n  \"column\": 2,\n  \"offset\": 3\n}",
	)?
}
