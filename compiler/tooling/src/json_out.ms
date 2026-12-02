// JSON text for the tooling documents: the stdlib encoder writes them from typed
// structs, escaping `<`, `>`, `&`, U+2028 and U+2029 as the C commands do.
import (
	Data from "@std/core.ms",
	StringifyOptions, stringify from "@std/data/json.ms",
)

// `value` as compact JSON.
export fn json_compact[T Data](value T) String! {
	return stringify(value, StringifyOptions(html_safe: true))
}

// `value` as JSON indented by two spaces.
export fn json_pretty[T Data](value T) String! {
	return stringify(value, StringifyOptions(indent: 2, html_safe: true))
}

// `value` as indented JSON for a place `depth` levels deep: every line after the first
// is indented by two spaces for each level, so it can sit inside a larger document.
export fn json_nested[T Data](value T, depth Int) String! {
	pad := "  ".repeat(depth)
	return ok(json_pretty(value)?.replace("\n", "\n" + pad))
}
