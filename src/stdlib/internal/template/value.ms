import (
	Bytes from "@std/bytes.ms",
	escape from "@std/data/html.ms",
	JsonValue, stringify from "@std/data/json.ms",
	BigInt, big_int_of_int, parse_big_int from "@std/math/math.ms",

	digits_end, number_scan from "@std/internal/json/lex.ms",
)

export fn missing_value_error(path &String) Error {
	return Error(
		f"template: no value for {path}", kind: "ENOENT",
		details: {"path": path.clone()}
	)
}

export fn invalid_filter_error(name, reason &String) Error {
	return Error(
		f"template: filter {name}: {reason}", kind: "EINVAL",
		details: {"filter": name.clone()}
	)
}

export fn partial_depth_error(name String, limit UInt) Error {
	return Error(
		f"template: partial {name} is nested more than {limit} deep; a partial may include itself",
		kind: "EOVERFLOW",
		details: {"partial": name},
	)
}

export fn unknown_partial_error(name String) Error {
	return Error(
		f"template: unknown partial {name}", kind: "ENOENT", details: {"partial": name}
	)
}

// Exact JSON-number comparison without Float rounding: validated coefficient bytes and
// a small decimal-order offset. Only exponent-bearing comparisons need arbitrary signed
// decimal-order arithmetic.

type ExactNumber {
	negative Bool
	coefficient Bytes
	first, end UInt
	offset Int
	exponent String
}

fn decimal_order(exponent &String, offset Int) BigInt {
	if exponent == "0" { return big_int_of_int(offset) }
	return parse_big_int(exponent).get_or(big_int_of_int(0)) + big_int_of_int(offset)
}

// Where the significant coefficient digits begin, and how many leading zeros preceded.
type Lead {
	first, zeros UInt
}

fn leading(chars &Bytes, start, end UInt) Lead {
	var first = start
	var zeros UInt = 0

	while first < end {
		byte := chars.get(first)
		if byte != b'0' and byte != b'.' { break }

		if byte == b'0' { zeros += 1 }
		first += 1
	}

	return Lead(first: first, zeros: zeros)
}

// Validates a JSON number while locating its coefficient and exponent. Raw
// NumberValue constructors need not have passed through the JSON parser.
fn exact_number(text &String) ExactNumber? {
	chars := text.view_bytes()
	n := chars.length()
	scan := number_scan(chars, n, 0)
	if not scan.ok or scan.end != n { return null }

	negative := chars.get(0) == b'-'
	start UInt := if negative { 1 } else { 0 }
	integer := digits_end(chars, n, start)
	coefficient_end := chars.index_of_byte(b'e') or chars.index_of_byte(b'E') or n
	exponent := if coefficient_end == n {
		"0"
	} else {
		text.view(coefficient_end + 1, text.length()).clone()
	}
	lead := leading(chars, start, coefficient_end)
	return ExactNumber(
		negative: negative and lead.first != coefficient_end,
		coefficient: chars.clone(), first: lead.first, end: coefficient_end,
		offset: ((integer - start).to_int() or 0) - (lead.zeros.to_int() or 0),
		exponent: exponent
	)
}

fn sign_of(x, y Int) Int {
	if x < y { return -1 }
	return if x > y { 1 } else { 0 }
}

// Orders the decimal magnitude (position of the leading digit) of two nonzero numbers.
fn magnitude_order(a, b &ExactNumber) Int {
	if a.exponent == "0" and b.exponent == "0" { return sign_of(a.offset, b.offset) }
	return decimal_order(a.exponent, a.offset).compare(
		decimal_order(b.exponent, b.offset)
	)
}

fn number_compare(a, b &ExactNumber) Int {
	if a.negative != b.negative { return if a.negative { -1 } else { 1 } }

	az := a.first == a.end
	bz := b.first == b.end
	if az or bz { return if az == bz { 0 } else if az { -1 } else { 1 } }

	var order = magnitude_order(a, b)
	if order == 0 { order = coefficient_compare(a, b) }
	return if a.negative { -order } else { order }
}

// Compares two JSON number strings exactly without Float rounding; null if either is
// not a valid JSON number.
export fn compare_json_numbers(left, right &String) Int? {
	integer := exact_integer(left)

	if integer != null {
		other_integer := exact_integer(right)
		if other_integer != null { return sign_of(integer, other_integer) }
	}

	a := exact_number(left)
	if a == null { return null }

	b := exact_number(right)
	if b == null { return null }

	return number_compare(a, b)
}

// Most unequal coefficients differ immediately. For a shared prefix, use the
// native string comparison instead of inspecting every byte in Manuscript.
fn coefficient_compare(a, b &ExactNumber) Int {
	x := a.coefficient.get(a.first)
	y := b.coefficient.get(b.first)
	if x != y { return if x < y { -1 } else { 1 } }

	return coefficient_text(a).compare(coefficient_text(b))
}

fn coefficient_text(number &ExactNumber) String {
	var end UInt = number.end

	while end > number.first + 1 {
		last := number.coefficient.get(end - 1)
		if last != b'0' and last != b'.' { break }

		end -= 1
	}

	// The lexical scan already validated ASCII; these byte ranges are UTF-8.
	return (number.coefficient.view(number.first, end).decode_utf8() or "").replace(
		".", ""
	)
}

// Common integer tokens compare directly without losing precision. Noncanonical
// or out-of-range text continues through the general exact-number path.
fn exact_integer(text &String) Int? {
	integer := text.parse_int()
	if integer != null {
		if text == f"{integer}" or text == "-0" { return integer }
	}
	return null
}

// Values a template reads: truthiness, text conversion, equality and ordering, and path
// walking.

export fn truthy(value &JsonValue) Bool {
	return match value {
		Null => false
		BoolValue(flag) => flag
		ArrayValue(list) => not list.is_empty()
		ObjectValue(members) => not members.is_empty()
		StringValue(text) => not text.is_empty()
		NumberValue(text) => number_is_nonzero(text)
	}
}

// Whether the number written as `text` is not zero; text that is not a number is true.
fn number_is_nonzero(text &String) Bool {
	integer := exact_integer(text)
	if integer != null { return integer != 0 }

	number := exact_number(text)
	return number == null or number.first != number.end
}

export fn to_text(value &JsonValue) String {
	return match value {
		Null => ""
		StringValue(text) => text.clone()
		BoolValue(flag) => if flag { "true" } else { "false" }
		NumberValue(text) => text.clone()
		_ => stringify(value: value).get_or("")
	}
}

fn number_text(hold value &JsonValue) &String? {
	return match value {
		NumberValue(text) => text
		_ => null
	}
}

// 0 null, 1 bool, 2 number, 3 string, 4 list, 5 object: values of different kinds are
// never equal.
fn kind_of(value &JsonValue) Int {
	return match value {
		Null => 0
		BoolValue(_) => 1
		NumberValue(_) => 2
		StringValue(_) => 3
		ArrayValue(_) => 4
		ObjectValue(_) => 5
	}
}

fn array_items(hold value &JsonValue) &List[JsonValue]? {
	return match value {
		ArrayValue(list) => list
		_ => null
	}
}

fn object_members(hold value &JsonValue) &Map[String, JsonValue]? {
	return match value {
		ObjectValue(members) => members
		_ => null
	}
}

fn arrays_equal(left, right &List[JsonValue]) Bool {
	if left.length() != right.length() { return false }

	for i in 0..left.length() {
		if not equal(left[i], right[i]) { return false }
	}
	return true
}

fn objects_equal(left, right &Map[String, JsonValue]) Bool {
	if left.length() != right.length() { return false }

	for key in left.keys() {
		other := right.get(key)
		if other == null { return false }
		if not equal(left.get(key) or JsonValue.Null, other) { return false }
	}

	return true
}

export fn equal(left, right &JsonValue) Bool {
	if kind_of(left) != kind_of(right) { return false }
	if number_text(left) != null { return compare_values(left, right) == 0 }

	left_arr := array_items(left)

	if left_arr != null {
		right_arr := array_items(right)
		return right_arr != null and arrays_equal(left_arr, right_arr)
	}

	left_obj := object_members(left)

	if left_obj != null {
		right_obj := object_members(right)
		return right_obj != null and objects_equal(left_obj, right_obj)
	}

	return to_text(left) == to_text(right) and left.is_null() == right.is_null()
}

// Orders two numbers: 2 when `right` is not a number or either is not a valid one.
fn compare_numbers(text &String, right &JsonValue) Int {
	other := number_text(right)
	if other == null { return 2 }

	return compare_json_numbers(text, other) or 2
}

// -1, 0, 1 for numbers or strings of the same kind; 2 when the values cannot be ordered.
export fn compare_values(left, right &JsonValue) Int {
	text := number_text(left)
	if text != null { return compare_numbers(text, right) }

	a := left.as_string()
	if a == null { return 2 }

	b := right.as_string()
	if b == null { return 2 }

	return a.compare(b)
}

fn member(value &JsonValue, key &String) JsonValue? {
	found := value.get(key)
	if found != null { return found.clone() }

	number := key.parse_int()

	if number != null {
		index := number.to_uint64()
		if index != null { return value.get_index(index).clone() }
	}

	return null
}

// Walks `parts[1..]` below `root`, copying only the member each step reaches, never the
// unused siblings.
export fn descend(root &JsonValue, parts &List[String]) JsonValue? {
	first := member(root, parts[1])
	if first == null { return null }

	var value = first

	for k in 2..parts.length() {
		next := member(value, parts[k]).clone()
		if next == null { return null }

		value = next
	}

	return value
}

fn text_value(text &String) JsonValue {
	return JsonValue.StringValue(text.clone())
}

// The template filters, applied to a value and its already evaluated arguments.

fn arg_text(name &String, args &List[JsonValue], at UInt) String! {
	if at >= args.length() {
		return error(invalid_filter_error(name: name, reason: "missing argument"))
	}
	return ok(to_text(args[at]))
}

// The text-to-text filters, or null when `name` is not one.
fn text_filter(name &String, input &JsonValue) String? {
	return match name.view(0, name.length()) {
		"upper" => to_text(input).upper()
		"lower" => to_text(input).lower()
		"trim" => to_text(input).trim().clone()
		"title" => to_text(input).title()
		"escape" => escape(to_text(input))
		_ => null
	}
}

// The filters that read the value's shape rather than its text, or null.
fn shape_filter(name &String, input &JsonValue) JsonValue? {
	return match name.view(0, name.length()) {
		"json" => text_value(stringify(value: input).get_or(""))
		"length" => JsonValue.NumberValue(f"{length_of(input)}")
		"reverse" => reverse_value(input)
		"first" => end_of(input, true)
		"last" => end_of(input, false)
		"keys" => keys_of(input)
		_ => null
	}
}

fn filter_replace(name, text &String, args &List[JsonValue]) JsonValue! {
	old := arg_text(name, args, 0)?
	new := arg_text(name, args, 1)?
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
	count := arg_text(name, args, 0)?
	limit := count.parse_int()
	if (limit == null) or (limit) < 0 {
		return error(invalid_filter_error(name: name, reason: "needs a count"))
	}

	return ok(text_value(truncated(text, limit.to_uint64() or 0)))
}

export fn apply_filter(
	name &String, input JsonValue, args &List[JsonValue]
) JsonValue! {
	plain := text_filter(name, input)
	if plain != null { return ok(text_value(plain)) }

	shaped := shape_filter(name, input)
	if shaped != null { return ok(shaped) }

	return match name.view(0, name.length()) {
		"join" => ok(text_value(join_values(input, arg_text(name, args, 0)?)))
		"contains" => if args.is_empty() {
			error(invalid_filter_error(name: name, reason: "missing argument"))
		} else {
			ok(JsonValue.BoolValue(contains_value(input, args[0])))
		}
		"replace" => filter_replace(name, to_text(input), args)
		"truncate" => filter_truncate(name, to_text(input), args)
		// `raw` and any other registered name pass through; unknown names fail at compile time.
		_ => ok(input)
	}
}

// Keeps at most `limit` bytes of `text` and adds `...` when it cut anything. The cut
// backs up to the start of a scalar, so a multi-byte character is dropped whole.
fn truncated(text &String, limit UInt) String {
	if text.length() <= limit { return text.clone() }

	raw := text.view_bytes()
	var end UInt = limit
	while end > 0 and raw.get(end) >= 128 and raw.get(end) < 192 {
		end -= 1
	}
	return f"{text.view(0, end)}..."
}

fn length_of(value &JsonValue) UInt {
	return match value {
		ArrayValue(list) => list.length()
		ObjectValue(members) => members.length()
		_ => to_text(value).length()
	}
}

fn reverse_value(value &JsonValue) JsonValue {
	return match value {
		ArrayValue(list) => JsonValue.ArrayValue(list.reversed())
		_ => text_value(to_text(value).reverse())
	}
}

fn end_of(value &JsonValue, first Bool) JsonValue {
	list := value.as_list()
	if list == null or list.is_empty() { return JsonValue.Null }

	return if first { list[0].clone() } else { list[list.length() - 1].clone() }
}

fn keys_of(value &JsonValue) JsonValue {
	members := value.as_map()
	if members == null { return JsonValue.ArrayValue([]) }

	return JsonValue.ArrayValue(
		members.keys().map(k => JsonValue.StringValue(k.clone()))
	)
}

fn join_values(value &JsonValue, sep &String) String {
	list := value.as_list()
	if list == null { return to_text(value) }

	return list.map(item => to_text(item)).join(sep)
}

fn contains_value(haystack, needle &JsonValue) Bool {
	return match haystack {
		ArrayValue(list) => list.any(item => equal(item, needle))
		ObjectValue(members) => members.contains(to_text(needle))
		_ => to_text(haystack).contains(to_text(needle))
	}
}

export fn is_blank_byte(b UInt8) Bool {
	return b == b' ' or b == b'\t' or b == b'\n' or b == b'\r'
}

fn is_comment_start(source &String, start UInt) Bool {
	s := source.view(start, source.length())
	cut UInt := if (
		s.starts_with("-") and (s.length() == 1 or is_blank_byte(s.view_bytes()[1]))
	) {
		1
	} else {
		0
	}
	return s.view(cut, s.length()).trim_start().starts_with("#")
}

fn scan_string_end(raw &Bytes, start UInt) UInt {
	var i = start + 1

	while i < raw.length() {
		if raw[i] == b'\\' and i + 1 < raw.length() {
			i += 2
		} else if raw[i] == b'"' {
			return i + 1
		} else {
			i += 1
		}
	}

	return raw.length()
}

export fn find_action_close(source &String, start UInt) UInt? {
	if is_comment_start(source, start) {
		rel := source.view(start, source.length()).index_of("}}")
		if rel == null { return null }

		return start + rel
	}

	raw := source.view_bytes()
	var i = start

	while i < raw.length() {
		if raw[i] == b'"' {
			i = scan_string_end(raw, i)
		} else if raw[i] == b'}' and i + 1 < raw.length() and raw[i + 1] == b'}' {
			return i
		} else {
			i += 1
		}
	}

	return null
}
