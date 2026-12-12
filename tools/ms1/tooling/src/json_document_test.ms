import (
	expect_equal from "@std/test/test.ms",

	FindingsDocument, JsonEntry, JsonPos, render from "./json_document.ms",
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

// The C commands write a diagnostic as code, subcode or severity, phase, message, then
// its position; a typed record cannot put the optional ones before the message.
test "render lists the members of a diagnostic in the order of the C commands" {
	var entry = JsonEntry("MS3001", "wrong", JsonPos("main.ms", 2, 3, 4))
	entry.phase = "type"
	entry.subcode = "MS3001.1"

	text := render(FindingsDocument(1, [entry]))
	code := (text.index_of("\"code\"") or 18446744073709551615).to_int_wrapping()
	subcode := (text.index_of("\"subcode\"") or 18446744073709551615).to_int_wrapping()
	phase := (text.index_of("\"phase\"") or 18446744073709551615).to_int_wrapping()
	message := (text.index_of("\"message\"") or 18446744073709551615).to_int_wrapping()
	position := (text.index_of("\"position\"") or 18446744073709551615).to_int_wrapping()
	expect_equal(
		code >= 0
		and code < subcode
		and subcode < phase
		and phase < message
		and message < position,
		true,
	)?
}
