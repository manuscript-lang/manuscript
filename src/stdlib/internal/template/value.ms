import (
	Bytes from "@std/bytes.ms",
	escape from "@std/data/html.ms",
	JsonValue, stringify from "@std/data/json.ms",

	digits_end, number_scan from "@std/internal/json/lex.ms",
	invalid_filter_error from "@std/internal/template/parse.ms",
)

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

fn unsigned_digits(text &String) String {
	chars := text.chars()
	var first UInt = 0
	while first < chars.length() and chars[first] == "0" { first += 1 }
	return if first == chars.length() {
		"0"
	} else {
		text.view(first, text.length()).clone()
	}
}

fn magnitude_compare(a, b &String) Int {
	if a.length() != b.length() { return if a.length() < b.length() { -1 } else { 1 } }
	return a.compare(b)
}

// The digit just before position `i`, or 0 at the start.
fn digit_before(chars &List[String], i UInt) Int {
	if i == 0 { return 0 }
	return chars[i - 1].parse_int() or 0
}

// Add or subtract unsigned decimal magnitudes. Subtraction requires a >= b.
fn magnitude_sum(a, b &String, subtract Bool) String {
	left := a.chars()
	right := b.chars()
	var i UInt = left.length()
	var j UInt = right.length()
	var carry = 0
	var out = ""

	while i > 0 or j > 0 {
		y := digit_before(right, j)
		var digit = digit_before(left, i) + (if subtract { -y } else { y }) + carry
		carry = 0

		if digit < 0 {
			digit += 10
			carry = -1
		} else if digit >= 10 {
			digit -= 10
			carry = 1
		}

		out += f"{digit}"
		if i > 0 { i -= 1 }
		if j > 0 { j -= 1 }
	}

	if carry > 0 { out += "1" }
	return unsigned_digits(out.reverse())
}

fn decimal_order(exponent &String, offset Int) String {
	if exponent == "0" { return f"{offset}" }

	negative := exponent.starts_with("-")
	magnitude := unsigned_digits(
		if negative or exponent.starts_with("+") {
			exponent.view(1, exponent.length()).clone()
		} else {
			exponent.clone()
		}
	)
	delta_text := f"{offset}"
	delta := if offset < 0 {
		delta_text.view(1, delta_text.length()).clone()
	} else {
		delta_text
	}
	var result = ""
	var result_negative = negative

	if negative == (offset < 0) {
		result = magnitude_sum(magnitude, delta, false)
	} else if magnitude_compare(magnitude, delta) >= 0 {
		result = magnitude_sum(magnitude, delta, true)
	} else {
		result = magnitude_sum(delta, magnitude, true)
		result_negative = offset < 0
	}

	return if result_negative and result != "0" { f"-{result}" } else { result }
}

fn order_compare(a, b &String) Int {
	an := a.starts_with("-")
	bn := b.starts_with("-")
	if an != bn { return if an { -1 } else { 1 } }

	comparison := magnitude_compare(
		if an { a.view(1, a.length()).clone() } else { a.clone() },
		if bn { b.view(1, b.length()).clone() } else { b.clone() }
	)
	return if an { -comparison } else { comparison }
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
export fn exact_number(text &String) ExactNumber? {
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

export fn sign_of(x, y Int) Int {
	if x < y { return -1 }
	return if x > y { 1 } else { 0 }
}

// Orders the decimal magnitude (position of the leading digit) of two nonzero numbers.
fn magnitude_order(a, b &ExactNumber) Int {
	if a.exponent == "0" and b.exponent == "0" { return sign_of(a.offset, b.offset) }
	return order_compare(
		decimal_order(a.exponent, a.offset), decimal_order(b.exponent, b.offset)
	)
}

export fn number_compare(a, b &ExactNumber) Int {
	if a.negative != b.negative { return if a.negative { -1 } else { 1 } }

	az := a.first == a.end
	bz := b.first == b.end
	if az or bz { return if az == bz { 0 } else if az { -1 } else { 1 } }

	var order = magnitude_order(a, b)
	if order == 0 { order = coefficient_compare(a, b) }
	return if a.negative { -order } else { order }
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
export fn exact_integer(text &String) Int? {
	integer := text.parse_int()
	if integer != null {
		if text == f"{integer}" or text == "-0" { return integer }
	}
	return null
}

// Values a template reads: truthiness, text conversion, equality and ordering, and path
// walking.

export fn truthy(value &JsonValue) Bool {
	if value.is_null() { return false }

	flag := value.as_bool()
	if flag != null { return flag }

	list := value.as_list()
	if list != null { return not list.is_empty() }

	members := value.as_map()
	if members != null { return not members.is_empty() }

	text := value.as_string()
	if text != null { return not text.is_empty() }

	number := number_text(value)
	if number == null { return true }

	return number_is_nonzero(number)
}

// Whether the number written as `text` is not zero; text that is not a number is true.
fn number_is_nonzero(text &String) Bool {
	integer := exact_integer(text)
	if integer != null { return integer != 0 }

	number := exact_number(text)
	if number != null { return number.first != number.end }

	return true
}

export fn to_text(value &JsonValue) String {
	if value.is_null() { return "" }

	text := value.as_string()
	if text != null { return text.clone() }

	flag := value.as_bool()
	if flag != null { return if flag { "true" } else { "false" } }

	found := number_text(value)
	if found != null { return found.clone() }

	return stringify(value: value).get_or("")
}

export fn number_text(hold value &JsonValue) &String? {
	return match value {
		NumberValue(text) => text
		_ => null
	}
}

// 0 null, 1 bool, 2 number, 3 string, 4 list, 5 object: values of different kinds are
// never equal.
fn kind_of(value &JsonValue) Int {
	if value.is_null() { return 0 }
	if value.as_bool() != null { return 1 }
	if number_text(value) != null { return 2 }
	if value.as_string() != null { return 3 }
	if value.as_list() != null { return 4 }

	return 5
}

export fn equal(left, right &JsonValue) Bool {
	if kind_of(left) != kind_of(right) { return false }
	if number_text(left) != null { return compare_values(left, right) == 0 }

	return to_text(left) == to_text(right) and left.is_null() == right.is_null()
}

// Orders two numbers: 2 when `right` is not a number or either is not a valid one.
fn compare_numbers(text &String, right &JsonValue) Int {
	other := number_text(right)
	if other == null { return 2 }

	integer := exact_integer(text)

	if integer != null {
		other_integer := exact_integer(other)
		if other_integer != null { return sign_of(integer, other_integer) }
	}

	a := exact_number(text)
	if a == null { return 2 }

	b := exact_number(other)
	if b == null { return 2 }

	return number_compare(a, b)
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

export fn text_value(text &String) JsonValue {
	return JsonValue.StringValue(text.clone())
}

// The template filters, applied to a value and its already evaluated arguments.

fn invalid(name, reason &String) Error {
	return invalid_filter_error(name: name, reason: reason)
}

fn arg_text(name &String, args &List[JsonValue], at UInt) String! {
	if at >= args.length() { return error(invalid(name, "missing argument")) }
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
	sep := arg_text(name, args, 0)?
	return ok(text_value(join_values(input, sep)))
}

fn filter_contains(name &String, input &JsonValue, args &List[JsonValue]) JsonValue! {
	if args.is_empty() { return error(invalid(name, "missing argument")) }
	return ok(JsonValue.BoolValue(contains_value(input, args[0])))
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
		return error(invalid(name, "needs a count"))
	}

	return ok(text_value(truncated(text, limit.to_uint64() or 0)))
}

export fn apply_filter(
	name &String, input JsonValue, args &List[JsonValue]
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
	return ok(input)
}

// Keeps at most `limit` bytes of `text` and adds `...` when it cut anything. The cut
// backs up to the start of a scalar, so a multi-byte character is dropped whole.
fn truncated(text &String, limit UInt) String {
	if text.length() <= limit { return text.clone() }

	raw := text.view_bytes()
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
	if list != null { return JsonValue.ArrayValue(list.reversed()) }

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
