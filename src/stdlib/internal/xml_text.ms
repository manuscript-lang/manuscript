// Character classes, error positions and reference decoding for the XML parser
// (`@std/data/xml.ms`).
import (
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",
)

export fn utf8_width(code Int) UInt {
	if code < 128 { return 1 }
	if code < 2048 { return 2 }
	if code < 65536 { return 3 }

	return 4
}

export fn is_space_code(code Int) Bool {
	return code == 0x20 or code == 0x09 or code == 0x0a or code == 0x0d
}

// A malformed-input error at byte offset `at`, with its line, column and reason.
export fn invalid_at(doc String, at UInt, reason String) Error {
	var line UInt = 1
	var column UInt = 1
	var index UInt = 0
	limit := doc.length()

	while index < at and index < limit {
		code := doc.scalar_at(index, default: 0)

		if code == 0x0a {
			line += 1
			column = 1
		} else {
			column += 1
		}

		index += utf8_width(code)
	}

	return Error(
		f"XML {line}:{column}: {reason}",
		kind: "EBADMSG",
		details: {
			"line": line.to_string(), "column": column.to_string(),
			"reason": reason.clone()
		},
	)
}

fn within(code, low, high Int) Bool {
	return code >= low and code <= high
}

fn is_ascii_letter(code Int) Bool {
	return (code >= 0x61 and code <= 0x7a) or (code >= 0x41 and code <= 0x5a)
}

fn is_ascii_digit(code Int) Bool {
	return code >= 0x30 and code <= 0x39
}

// XML 1.0 processes other 1.x versions using the same grammar (section 2.8).
export fn is_version(text String) Bool {
	if not text.starts_with("1.") or text.length() <= 2 { return false }

	var at UInt = 2
	limit := text.length()

	while at < limit {
		if not is_ascii_digit(text.scalar_at(at, default: 0)) { return false }

		at += 1
	}

	return true
}

fn is_encoding_char(code Int, first Bool) Bool {
	if is_ascii_letter(code) { return true }
	if first { return false }

	return is_ascii_digit(code) or code == 0x2e or code == 0x5f or code == 0x2d
}

export fn is_encoding_name(text String) Bool {
	count := text.length()
	var at UInt = 0

	while at < count {
		if not is_encoding_char(text.scalar_at(at, default: 0), at == 0) {
			return false
		}

		at += 1
	}

	return count > 0
}

fn is_ascii_name_start(code Int) Bool {
	return is_ascii_letter(code) or code == 0x5f or code == 0x3a
}

// The ASCII characters that continue a name but cannot start one.
fn is_ascii_name_extra(code Int) Bool {
	return code == 0x2d or code == 0x2e or is_ascii_digit(code)
}

fn is_name_start_low(code Int) Bool {
	return (
		within(code, 0xc0, 0xd6) or within(code, 0xd8, 0xf6)
		or within(code, 0xf8, 0x2ff) or within(code, 0x370, 0x37d)
		or within(code, 0x37f, 0x1fff) or within(code, 0x200c, 0x200d)
	)
}

fn is_name_start_high(code Int) Bool {
	return (
		within(code, 0x2070, 0x218f) or within(code, 0x2c00, 0x2fef)
		or within(code, 0x3001, 0xd7ff) or within(code, 0xf900, 0xfdcf)
		or within(code, 0xfdf0, 0xfffd) or within(code, 0x10000, 0xeffff)
	)
}

// XML 1.0 (Fifth Edition), production [4] NameStartChar.
export fn is_name_start(code Int) Bool {
	if code < 0x80 { return is_ascii_name_start(code) }
	return is_name_start_low(code) or is_name_start_high(code)
}

// XML 1.0 (Fifth Edition), productions [4] NameStartChar and [4a] NameChar. Letters are
// tested first: they are most names.
export fn is_name_char(code Int, first Bool) Bool {
	if is_ascii_letter(code) { return true }

	if code < 0x80 {
		if code == 0x5f or code == 0x3a { return true }
		return not first and is_ascii_name_extra(code)
	}

	if is_name_start(code) { return true }
	if first { return false }

	return (code == 0xb7 or within(code, 0x300, 0x36f) or within(code, 0x203f, 0x2040))
}

// Whether a code point is in XML 1.0's Char production, which excludes NUL, most
// controls, and U+FFFE and U+FFFF.
export fn is_xml_char(code Int) Bool {
	if code == 9 or code == 10 or code == 13 { return true }
	return (
		(code >= 32 and code <= 55295) or (code >= 57344 and code <= 65533)
		or (code >= 65536 and code <= 1114111)
	)
}

// The value of a character reference's digits, or null for an empty run, a sign, or any
// non-digit.
fn digits(text String, radix Int) Int? {
	if text.is_empty() or text.starts_with("+") or text.starts_with("-") { return null }

	value := parse_int(text, radix)
	if value.is_error() { return null }

	return value.get_or(0)
}

fn scalar(doc String, at UInt, value Int?) String! {
	if (value == null) or not is_xml_char(value) {
		return error(invalid_at(doc, at, "invalid character reference"))
	}

	text := from_scalars([(value)])
	if text.is_error() {
		return error(invalid_at(doc, at, "invalid character reference"))
	}

	return ok(text.get())
}

fn predefined_entity(entity String) String? {
	if entity == "lt" { return "<" }
	if entity == "gt" { return ">" }
	if entity == "amp" { return "&" }
	if entity == "quot" { return "\"" }
	if entity == "apos" { return "'" }

	return null
}

// The text a reference body (the part between `&` and `;`) stands for.
fn entity_text(entity, doc String, here UInt) String! {
	predefined := predefined_entity(entity)
	if predefined != null { return ok(predefined) }
	if entity.starts_with("#x") {
		return scalar(doc, here, digits(entity.view(2, entity.length()), 16))
	}
	if entity.starts_with("#") {
		return scalar(doc, here, digits(entity.view(1, entity.length()), 10))
	}

	return error(invalid_at(doc, here, f"unknown entity `&{entity};`"))
}

// Decodes the five predefined entities and numeric references; any other `&name;` is
// invalid.
export fn decode(text, doc String, start UInt) String! {
	if not text.contains("&") { return ok(text.clone()) }

	var out = ""

	// Every piece after the first starts right after an `&`, so each is scanned once.
	pieces := text.split("&")
	out += pieces[0]

	var index UInt = 1

	// The byte offset in the document of the `&` that starts the current piece.
	var ampersand = start + pieces[0].length()

	while index < pieces.length() {
		tail := pieces[index]
		index += 1

		here := ampersand
		ampersand += 1 + tail.length()

		end := tail.index_of(";")
		if end == null {
			return error(invalid_at(doc, here, "an entity reference must end with `;`"))
		}

		out += entity_text(tail.view(0, end), doc, here)?
		out += tail.view((end) + 1, tail.length())
	}

	return ok(out)
}
