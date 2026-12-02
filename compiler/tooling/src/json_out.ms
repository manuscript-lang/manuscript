// JSON text for the tooling documents: the stdlib encoder writes them from typed
// structs, and the characters the C commands escape as `\uXXXX` (`<`, `>`, `&`, U+2028,
// U+2029) are escaped the same way. Those characters occur only inside strings, so
// replacing them in the finished text changes nothing else.
import (
	Data from "@std/core.ms",
	StringifyOptions, stringify from "@std/data/json.ms",
)

fn html_safe(text String) String {
	return text.replace("<", "\\u003c").replace(">", "\\u003e").replace(
		"&",
		"\\u0026",
	).replace("\u{2028}", "\\u2028").replace("\u{2029}", "\\u2029")
}

// `value` as compact JSON.
export fn json_compact[T Data](value T) String! {
	return ok(html_safe(stringify(value)?))
}

// `value` as JSON indented by two spaces.
export fn json_pretty[T Data](value T) String! {
	return ok(html_safe(stringify(value, StringifyOptions(indent: 2))?))
}

// `value` as indented JSON for a place `depth` levels deep: every line after the first
// is indented by two spaces for each level, so it can sit inside a larger document.
export fn json_nested[T Data](value T, depth Int) String! {
	pad := "  ".repeat(depth)
	return ok(json_pretty(value)?.replace("\n", "\n" + pad))
}
