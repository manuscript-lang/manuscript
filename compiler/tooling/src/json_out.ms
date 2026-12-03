// JSON text for the tooling documents: the stdlib encoder writes them from typed
// structs, escaping `<`, `>`, `&`, U+2028 and U+2029 as the C commands do.
import (
	Data from "@std/core.ms",
	JsonValue, StringifyOptions, parse, stringify from "@std/data/json.ms",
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

// `value` as indented JSON with its top-level members in `order`, then any it names no
// place for. A typed record writes its fields in declaration order, and a required
// field cannot follow an optional one, so a document whose members have a fixed order
// that puts an optional first (the `ms test --json` of C) states that order here.
export fn json_pretty_ordered[T Data](value T, order List[String]) String! {
	text := json_pretty(value)?
	parsed := parse(text)?

	match parsed {
		ObjectValue(values) => return ok(json_pretty(in_order(values, order))?)
		_ => return ok(text)
	}
}

fn in_order(values Map[String, JsonValue], order List[String]) JsonValue {
	var members = Map[String, JsonValue]()

	for key in order {
		member := values.get(key)
		if member != null { members[key.clone()] = member.clone() }
	}

	for key in values.keys() {
		if not members.contains(key) { members[key.clone()] = values[key].clone() }
	}
	return ObjectValue(members)
}
