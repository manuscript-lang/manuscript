import (
	JsonValue, stringify from "@std/data/json.ms",

	exact_integer,
	exact_number,
	number_compare,
	sign_of from "@std/internal/template/number.ms",
)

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
	match value {
		NumberValue(text) => return text
		_ => return null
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
