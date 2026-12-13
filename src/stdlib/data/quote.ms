import escape_text, escape_width, next_escape from "@std/internal/text/escape.ms"

// Wraps text in double quotes and escapes it the way JSON does. A control character
// below U+0020 gets its short JSON escape where one exists, otherwise \uXXXX. U+007F is
// always escaped as \uXXXX. Pass `escape_c1: true` to escape U+0080 to U+009F too, and
// `html_safe: true` to escape `<`, `>`, `&`, U+2028 and U+2029 so the result can sit in an
// HTML script block or be read as JavaScript.
export fn quote_text(text &String, escape_c1, html_safe Bool = false) String {
	bytes := text.view_bytes()
	n := bytes.length()
	var result = ""
	result.reserve(n + 4)
	result += "\""

	var run UInt = 0
	var at = next_escape(bytes, 0, true, escape_c1, html_safe)

	while at < n {
		result += text.view(run, at)
		result += escape_text(bytes, at)
		run = at + escape_width(bytes, at)
		at = next_escape(bytes, run, true, escape_c1, html_safe)
	}

	result += text.view(run, n)
	result += "\""
	return result
}
