// TOML 1.0 parser and writer implemented in Manuscript. `parse` reads a document into a
// `TomlValue` table, and `stringify` writes one back.
import (
	quote_text from "@std/data/quote.ms",

	Document, Node, read_document from "@std/internal/toml_read.ms",
	Scalar, datetime_valid from "@std/internal/toml_scalar.ms",
)

// A TOML value. Date and time values retain their original TOML text.
export enum TomlValue {
	// Text decoded from TOML basic or literal string syntax.
	StringValue(
		// Unicode contents after the applicable escapes and multiline rules.
		value String
	)
	// A parsed whole number; out-of-range input is rejected rather than truncated.
	IntValue(
		// Exact signed integer value of the accepted TOML numeric token.
		value Int
	)
	// A parsed floating-point number, including TOML infinity and NaN spellings.
	FloatValue(
		// Numeric value of the accepted floating token, preserving signed zero.
		value Float
	)
	// A TOML true or false value; other capitalizations are invalid.
	BoolValue(
		// The decoded boolean from the lowercase TOML token.
		value Bool
	)
	// A validated local/offset date or time token, retained as text.
	DateTimeValue(
		// Original accepted TOML date/time spelling, without a timezone conversion.
		text String
	)
	// An ordered array; elements can have different TOML value kinds.
	ArrayValue(
		// Element values in document order, with ordinary mutable list storage.
		values List[TomlValue]
	)
	// An insertion-ordered table; parse returns this case even for an empty document.
	TableValue(
		// String-keyed entries produced by assignments, dotted keys and table headers.
		values Map[String, TomlValue]
	)
}

// Limits for `parse` on input bytes, nesting depth and parsed values. A field set to
// null adds no limit. The defaults, depth 10,000 and 1,000,000 values, guard against
// deeply nested or very large documents. A negative limit returns `EINVAL`.
export type TomlOptions {
	// Maximum UTF-8 input bytes before CRLF normalization; null adds no budget.
	max_bytes Int? = null
	// Maximum value depth, including scalar leaves and implicit tables, with the root
	// at one.
	max_depth Int? = 10000
	// Maximum containers and leaves, excluding keys; checked during parsing and
	// materialization.
	max_values Int? = 1000000
}

// Counts the values of the finished document against the limits.
type Budget {
	values Int
	max_depth, max_values Int?
}

fn within(value Int, limit Int?) Bool {
	maximum := limit
	if maximum != null { return value <= maximum }

	return true
}

fn limit_exceeded() Error {
	return Error("TOML limit exceeded", kind: "EOVERFLOW")
}

fn scalar_value(value Scalar) TomlValue {
	match value {
		StringScalar(text) => return TomlValue.StringValue(text.clone())
		IntScalar(number) => return TomlValue.IntValue(number)
		FloatScalar(number) => return TomlValue.FloatValue(number)
		BoolScalar(flag) => return TomlValue.BoolValue(flag)
		DateScalar(text) => return TomlValue.DateTimeValue(text.clone())
	}
}

fn table_value(
	doc Document, id, depth Int, var budget Budget
) Result[TomlValue, Error] {
	var entries = Map[String, TomlValue]()
	for entry in doc.entries[id] {
		entries.add(
			entry.key.clone(), materialize(doc, entry.value, (depth + 1), budget)?
		)
	}
	return ok(TomlValue.TableValue(entries))
}

fn array_value(
	doc Document, values List[Node], depth Int, var budget Budget
) Result[TomlValue, Error] {
	var result List[TomlValue] = []
	for value in values { result.append(materialize(doc, value, (depth + 1), budget)?) }
	return ok(TomlValue.ArrayValue(result))
}

fn table_array_value(
	doc Document, slot, depth Int, var budget Budget
) Result[TomlValue, Error] {
	var result List[TomlValue] = []
	for id in doc.arrays[slot] {
		result.append(materialize(doc, Node.TableNode(id), (depth + 1), budget)?)
	}
	return ok(TomlValue.ArrayValue(result))
}

fn materialize(doc Document, node Node, depth Int, var budget Budget) TomlValue! {
	if not within(depth, budget.max_depth) { return error(limit_exceeded()) }

	budget.values += 1
	if not within(budget.values, budget.max_values) {
		return error(limit_exceeded())
	}

	match node {
		Leaf(value) => return ok(scalar_value(value))
		TableNode(id) => return table_value(doc, id, depth, budget)
		ArrayNode(values) => return array_value(doc, values, depth, budget)
		TableArray(slot) => return table_array_value(doc, slot, depth, budget)
	}
}

fn check_options(options TomlOptions) Void! {
	for limit in [options.max_bytes, options.max_depth, options.max_values] {
		value := limit
		if value != null {
			if value < 0 { return error(Error("invalid TOML input", kind: "EINVAL")) }
		}
	}
}

// Parses a TOML document into a `TableValue`, which is empty for an empty document.
// Invalid TOML returns an `Error` with kind `EBADMSG` that reports the source line and
// column. A limit in `options` that the document exceeds returns `EOVERFLOW`.
export fn parse(text String, options TomlOptions = TomlOptions()) TomlValue! {
	check_options(options)?
	if not within(text.length(), options.max_bytes) {
		return error(limit_exceeded())
	}

	// TOML permits CR only as part of CRLF.
	raw := if text.contains("\r") {
		text.replace("\r\n", "\n").to_bytes()
	} else {
		text.to_bytes()
	}
	doc := read_document(raw, options.max_depth, options.max_values)?
	var budget = Budget(
		max_depth: options.max_depth, max_values: options.max_values, values: 0
	)
	return materialize(doc, Node.TableNode(doc.root), 1, budget)
}

type Writer {
	out String
	started Bool
}

fn format_key(key String) String {
	var bare = key != ""
	for c in key.chars() {
		if not "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-".contains(
			c
		) {
			bare = false
		}
	}
	if bare { return key.clone() }

	return quote_text(key, escape_c1: false)
}

fn format_float(value Float) String {
	if value.is_nan() { return "nan" }

	if not value.is_finite() {
		if value < 0.0 { return "-inf" }
		return "inf"
	}

	text := value.to_string()
	if (text.contains(".") or text.contains("e") or text.contains("E")) { return text }

	return text.concat(".0")
}

fn inline_table(values Map[String, TomlValue]) String {
	if values.is_empty() { return "{}" }

	var out = "{ "
	var first = true

	for entry in values {
		if not first { out += ", " }
		out += format_key(entry.key)
		out += " = "
		out += inline_value(entry.value)
		first = false
	}

	out += " }"
	return out
}

fn inline_value(value TomlValue) String {
	match value {
		StringValue(text) => return quote_text(text, escape_c1: false)
		IntValue(number) => return number.to_string()
		FloatValue(number) => return format_float(number)
		BoolValue(flag) => return flag.to_string()
		DateTimeValue(text) => return text.clone()
		ArrayValue(values) => {
			parts := values.map(item => inline_value(item))
			return "[".concat(parts.join(", ")).concat("]")
		}
		TableValue(values) => return inline_table(values)
	}
}

fn table_items(values List[TomlValue]) List[Map[String, TomlValue]] {
	var tables List[Map[String, TomlValue]] = []

	for item in values {
		match item {
			TableValue(table) => tables.append(table.clone())
			_ => return []
		}
	}

	return tables
}

fn dotted(path List[String]) String {
	return path.map(key => format_key(key)).join(".")
}

fn emit_header(var writer Writer, header String) Void {
	if writer.started { writer.out += "\n" }
	writer.out += header
	writer.out += "\n"
	writer.started = true
}

fn all_tables(values List[TomlValue]) Bool {
	for item in values {
		match item {
			TableValue(_) => void
			_ => return false
		}
	}

	return true
}

fn section_kind(value TomlValue) Int {
	match value {
		TableValue(_) => return 1
		ArrayValue(elements) => {
			if not elements.is_empty() and all_tables(elements) { return 2 }
			return 0
		}
		_ => return 0
	}
}

fn emit_one(
	var writer Writer, path List[String], brackets String, table Map[String, TomlValue]
) Void {
	if brackets == "[[" {
		emit_header(writer, "[[".concat(dotted(path)).concat("]]"))
	} else {
		emit_header(writer, "[".concat(dotted(path)).concat("]"))
	}

	emit_table(writer, path, table)
}

// Writes the `key = value` lines of a table, which come before its sections.
fn emit_entries(var writer Writer, values Map[String, TomlValue]) Void {
	for entry in values {
		if section_kind(entry.value) == 0 {
			writer.out += format_key(entry.key)
			writer.out += " = "
			writer.out += inline_value(entry.value)
			writer.out += "\n"
		}
	}
}

// Writes the section of a table value, or one section per table of a table array.
fn emit_section(var writer Writer, path List[String], value TomlValue) Void {
	match value {
		TableValue(table) => emit_one(
			writer: writer, path: path, brackets: "[", table: table
		)
		ArrayValue(elements) => emit_array_sections(writer, path, elements)
		_ => void
	}
}

fn emit_array_sections(
	var writer Writer, path List[String], elements List[TomlValue]
) Void {
	if elements.is_empty() or not all_tables(elements) { return }

	for table in table_items(elements) {
		emit_one(writer: writer, path: path, brackets: "[[", table: table)
	}
}

fn emit_table(
	var writer Writer, path List[String], values Map[String, TomlValue]
) Void {
	emit_entries(writer, values)

	for entry in values {
		var child = path.clone()
		child.append(entry.key.clone())
		emit_section(writer, child, entry.value)
	}
}

fn datetimes_valid(value TomlValue) Bool {
	match value {
		DateTimeValue(text) => return datetime_valid(text)
		ArrayValue(values) => {
			for item in values {
				if not datetimes_valid(item) { return false }
			}
			return true
		}
		TableValue(values) => {
			for entry in values {
				if not datetimes_valid(entry.value) { return false }
			}
			return true
		}
		_ => return true
	}
}

// Writes a table value as a TOML document. Tables and arrays of tables use headers;
// other values are written inline. A `value` that is not a `TableValue`, or that holds
// a malformed date or time, returns `EINVAL`. Output longer than `max_bytes` returns
// `EOVERFLOW`.
export fn stringify(value TomlValue, max_bytes Int? = null) String! {
	limit := max_bytes
	if limit != null {
		if limit < 0 { return error(Error("invalid TOML input", kind: "EINVAL")) }
	}
	if not datetimes_valid(value) {
		return error(Error("invalid TOML input", kind: "EINVAL"))
	}

	var writer = Writer("", started: false)

	match value {
		TableValue(values) => emit_table(writer, [], values)
		_ => return error(Error("invalid TOML input", kind: "EINVAL"))
	}

	text := writer.out.clone()
	if not within(text.length(), max_bytes) {
		return error(Error("TOML limit exceeded", kind: "EOVERFLOW"))
	}

	return ok(text)
}
