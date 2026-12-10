import (
	escape from "@std/data/html.ms",
	JsonValue, stringify from "@std/data/json.ms",

	invalid_filter_error from "@std/internal/template/error.ms",
	equal, text_value, to_text from "@std/internal/template/value.ms",
)

// The template filters, applied to a value and its already evaluated arguments.

fn invalid(name, reason &String) Error {
	return invalid_filter_error(name: name, reason: reason)
}

fn arg_text(name &String, args &List[JsonValue], at UInt) String! {
	if at >= args.length() { return error(invalid(name.clone(), "missing argument")) }
	return ok(to_text(args[at]))
}

// The text-to-text filters, or null when `name` is not one.
fn text_filter(name, text &String) String? {
	if name == "upper" { return text.upper() }
	if name == "lower" { return text.lower() }
	if name == "trim" { return text.trim().clone() }
	if name == "title" { return text.title() }
	if name == "escape" { return escape(text) }

	return null
}

// The filters that read the value's shape rather than its text, or null.
fn shape_filter(name &String, input &JsonValue) JsonValue? {
	if name == "json" { return text_value(stringify(value: input).get_or("")) }
	if name == "length" { return JsonValue.NumberValue(f"{length_of(input)}") }
	if name == "reverse" { return reverse_value(input) }
	if name == "first" or name == "last" { return end_of(input, name == "first") }
	if name == "keys" { return keys_of(input) }

	return null
}

fn filter_join(name &String, input &JsonValue, args &List[JsonValue]) JsonValue! {
	sep := arg_text(name.clone(), args, 0)?
	return ok(text_value(join_values(input, sep)))
}

fn filter_contains(name &String, input &JsonValue, args &List[JsonValue]) JsonValue! {
	if args.is_empty() { return error(invalid(name.clone(), "missing argument")) }
	return ok(JsonValue.BoolValue(contains_value(input, args[0])))
}

fn filter_replace(name, text &String, args &List[JsonValue]) JsonValue! {
	old := arg_text(name.clone(), args, 0)?
	new := arg_text(name.clone(), args, 1)?
	return ok(
		text_value(
			if old.is_empty() {
				text.clone()
			} else {
				text.replace(old, new)
			}
		)
	)
}

fn filter_truncate(name, text &String, args &List[JsonValue]) JsonValue! {
	count := arg_text(name.clone(), args, 0)?
	limit := count.parse_int()
	if (limit == null) or (limit) < 0 {
		return error(invalid(name.clone(), "needs a count"))
	}

	return ok(text_value(truncated(text, limit.to_uint64() or 0)))
}

export fn apply_filter(
	name &String, input &JsonValue, args &List[JsonValue]
) JsonValue! {
	text := to_text(input)
	plain := text_filter(name, text)
	if plain != null { return ok(text_value(plain)) }

	shaped := shape_filter(name, input)
	if shaped != null { return ok(shaped) }
	if name == "join" { return filter_join(name, input, args) }
	if name == "contains" { return filter_contains(name, input, args) }
	if name == "replace" { return filter_replace(name, text, args) }
	if name == "truncate" { return filter_truncate(name, text, args) }

	// `raw` and any other registered name pass through; unknown names fail at compile time.
	return ok(input.clone())
}

// Keeps at most `limit` bytes of `text` and adds `...` when it cut anything. The cut
// backs up to the start of a scalar, so a multi-byte character is dropped whole.
fn truncated(text &String, limit UInt) String {
	if text.length() <= limit { return text.clone() }

	raw := text.as_bytes()
	var end UInt = limit
	while end > 0 and raw.get(end).to_int() >= 128 and raw.get(end).to_int() < 192 {
		end -= 1
	}
	return f"{text.view(0, end)}..."
}

fn length_of(value &JsonValue) UInt {
	list := value.as_list()
	if list != null { return list.length() }

	members := value.as_map()
	if members != null { return members.length() }

	return to_text(value).length()
}

fn reverse_value(value &JsonValue) JsonValue {
	list := value.as_list()
	if list != null { return JsonValue.ArrayValue(list.reversed().clone()) }

	return text_value(to_text(value).reverse())
}

fn end_of(value &JsonValue, first Bool) JsonValue {
	list := value.as_list()

	if list != null {
		if list.is_empty() { return JsonValue.Null }
		if first { return list[0].clone() }

		return list[list.length() - 1].clone()
	}

	return JsonValue.Null
}

fn keys_of(value &JsonValue) JsonValue {
	var keys = List[JsonValue]()
	members := value.as_map()
	if members != null {
		for key in members.keys() {
			keys.append(JsonValue.StringValue(key.clone()))
		}
	}
	return JsonValue.ArrayValue(keys)
}

fn join_values(value &JsonValue, sep &String) String {
	var parts = List[String]()
	list := value.as_list()

	if list != null {
		for item in list {
			parts.append(to_text(item))
		}
		return parts.join(sep)
	}

	return to_text(value)
}

fn contains_value(haystack, needle &JsonValue) Bool {
	list := haystack.as_list()

	if list != null {
		for item in list {
			if equal(item, needle) { return true }
		}
		return false
	}

	members := haystack.as_map()
	if members != null {
		return members.contains(to_text(needle))
	}

	return to_text(haystack).contains(to_text(needle))
}
