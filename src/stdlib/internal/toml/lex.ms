import (
	Bytes from "@std/bytes.ms",
	TomlValue from "@std/data/toml.ms",
	log, parse_int, sqrt from "@std/math/math.ms",
	from_scalars from "@std/string.ms",

	ascii_alnum, ascii_digit, ascii_hex, byte_at from "@std/internal/text/ascii.ms",
	place_of from "@std/internal/text/utf8.ms",
	days_in_month from "@std/internal/time/time.ms",
)

// Byte-level lexing for the TOML parser (`@std/data/toml.ms`): the cursor over the
// document, error positions, whitespace and comments, strings, and key paths.

// Byte values the parser tests.
export TAB := 9
export NEWLINE := 10
export SPACE := 32
export DOUBLE_QUOTE := 34
export HASH := 35
export SINGLE_QUOTE := 39
export COMMA := 44
export DOT := 46
export EQUALS := 61
export LEFT_BRACKET := 91
export BACKSLASH := 92
export RIGHT_BRACKET := 93
export LEFT_BRACE := 123
export RIGHT_BRACE := 125

// The document is read as UTF-8 bytes; `pos` is a byte offset and line/column are
// derived from it only when an error is reported.
export type Lexer {
	data Bytes
	pos UInt
}

// The byte at `pos` as an Int, or -1 past either end of the document.

// The cursor as its own value, which stays valid while the lexer moves.
export fn cursor(lex &Lexer) UInt {
	return lex.pos
}

// The byte at the cursor, or -1 at the end of the document.
export fn peek(lex &Lexer) Int {
	return byte_at(lex.data, lex.pos)
}

export fn ahead(lex &Lexer, offset UInt) Int {
	return byte_at(lex.data, lex.pos + offset)
}

// Consumes one byte and returns it, or returns -1 without moving at the end.
export fn advance(var lex &Lexer) Int {
	b := byte_at(lex.data, lex.pos)
	if b >= 0 { lex.pos += 1 }
	return b
}

// A malformed-input error at a one-based source position.
export fn toml_invalid(line, column Int, reason &String) Error {
	return Error(
		f"TOML {line}:{column}: {reason}", kind: "EBADMSG",
		details: {"line": line.to_string(), "column": column.to_string()}
	)
}

export fn invalid_at(lex &Lexer, pos UInt, reason &String) Error {
	place := place_of(lex.data, pos)
	return toml_invalid(line: place.line, column: place.column, reason: reason)
}

export fn invalid(lex &Lexer, reason &String) Error {
	return invalid_at(lex, lex.pos, reason)
}

// The text between two byte offsets of the document.
export fn slice_text(lex &Lexer, start, end UInt) String {
	return lex.data.view(start, end).decode_utf8() or ""
}

// Skips blanks, and in multiline mode also newlines and comments.
export fn space(var lex &Lexer, multiline Bool) Void {
	var pos = cursor(lex)

	while true {
		var b = byte_at(lex.data, pos)

		if b == SPACE or b == TAB or (multiline and b == NEWLINE) {
			pos += 1
		} else if multiline and b == HASH {
			while b >= 0 and b != NEWLINE {
				pos += 1
				b = byte_at(lex.data, pos)
			}
		} else {
			break
		}
	}

	lex.pos = pos
}

// Whether a byte is a control character that a string may not contain unescaped.
fn string_control(b Int, multiline Bool) Bool {
	return (b < 32 and b != TAB and not (multiline and b == NEWLINE)) or b == 127
}

fn quote_char(quote Int) String {
	if quote == DOUBLE_QUOTE { return "\"" }
	return "'"
}

export fn bare_key_byte(b Int) Bool {
	return ascii_alnum(b) or b == 95 or b == 45
}

// Whether a byte ends a bare value token.
export fn token_end(b Int) Bool {
	return (
		b < 0 or b == NEWLINE or b == TAB or b == HASH or b == COMMA
		or b == RIGHT_BRACKET or b == RIGHT_BRACE or b == SPACE
	)
}

// Consumes the `""` that turns an opening quote into a multiline delimiter, and the
// newline directly after it. Keys are never multiline.
fn open_multiline(var lex &Lexer, quote Int, key Bool) Bool {
	if key or peek(lex) != quote or ahead(lex, 1) != quote { return false }

	advance(lex)
	advance(lex)
	if peek(lex) == NEWLINE { advance(lex) }
	return true
}

// A single-line string without escapes is one slice of the document; null when the
// string needs the general scanner.
fn plain_string(var lex &Lexer, quote Int) String? {
	var end = cursor(lex)
	var b = byte_at(lex.data, end)

	while (
		b != quote and b >= 0 and not string_control(b, false)
		and (b != BACKSLASH or quote == SINGLE_QUOTE)
	) {
		end += 1
		b = byte_at(lex.data, end)
	}

	if b != quote { return null }

	text := slice_text(lex, lex.pos, end)
	lex.pos = end + 1
	return text
}

// After a quote byte: the text a closing delimiter adds (the quotes it carries beyond
// the delimiter), or null when the quote does not close the string.
fn closing_quotes(var lex &Lexer, quote Int, multiline Bool) String? {
	if not multiline { return "" }
	if peek(lex) != quote or ahead(lex, 1) != quote { return null }

	advance(lex)
	advance(lex)

	var extra = ""

	while peek(lex) == quote and extra.length() < 2 {
		advance(lex)
		extra += quote_char(quote)
	}

	return extra
}

fn blank_or_newline(b Int) Bool {
	return b == SPACE or b == TAB or b == NEWLINE
}

// Skips a backslash, blanks, a newline and all whitespace after it.
fn skip_line_continuation(var lex &Lexer) Void! {
	while peek(lex) == SPACE or peek(lex) == TAB { advance(lex) }
	if advance(lex) != NEWLINE {
		return error(invalid(lex, "expected escaped newline"))
	}

	while blank_or_newline(peek(lex)) { advance(lex) }
}

fn unicode_escape(var lex &Lexer, count UInt) String! {
	digits_start := cursor(lex)
	for ignored in 0..count {
		if not ascii_hex(advance(lex)) {
			return error(invalid(lex, "invalid Unicode escape"))
		}
	}

	parsed := parse_int(slice_text(lex, digits_start, lex.pos), 16)
	if parsed.is_error() { return error(invalid(lex, "invalid Unicode escape")) }
	if text := from_scalars([parsed.get()]) { return ok(text) }

	return error(invalid(lex, "invalid Unicode scalar"))
}

// The text of a single-character escape after its backslash, or null.
fn simple_escape(escaped Int) String? {
	if escaped == 98 { return "\u{8}" }
	if escaped == 116 { return "\t" }
	if escaped == 110 { return "\n" }
	if escaped == 102 { return "\u{c}" }
	if escaped == 114 { return "\r" }
	if escaped == DOUBLE_QUOTE { return "\"" }
	if escaped == BACKSLASH { return "\\" }

	return null
}

// The text one escape stands for, after its backslash; empty for an escaped newline
// in a multiline string.
fn escape(var lex &Lexer, multiline Bool) String! {
	if multiline and blank_or_newline(peek(lex)) {
		skip_line_continuation(lex)?
		return ok("")
	}

	escaped := advance(lex)
	simple := simple_escape(escaped)
	if simple != null { return ok(simple) }
	if escaped == 117 { return unicode_escape(lex, 4) }
	if escaped == 85 { return unicode_escape(lex, 8) }

	return error(invalid(lex, "invalid string escape"))
}

// The general string scanner. Appends through slices: per-character concatenation is
// quadratic on long strings.
fn scan_string(var lex &Lexer, quote Int, multiline Bool) String! {
	var result = ""
	var run = cursor(lex)

	while true {
		c := advance(lex)
		if c < 0 { return error(invalid(lex, "unterminated string")) }

		if c == quote {
			end := lex.pos - 1
			tail := closing_quotes(lex, quote, multiline)

			if tail != null {
				result += slice_text(lex, run, end)
				result += tail
				return ok(result)
			}

			continue
		}

		if string_control(c, multiline) {
			return error(invalid(lex, "control character in string"))
		}
		if c != BACKSLASH or quote == SINGLE_QUOTE { continue }

		result += slice_text(lex, run, lex.pos - 1)
		result += escape(lex, multiline)?
		run = lex.pos
	}
}

// Basic and literal strings, including multiline delimiters and escaped newline
// folding.
export fn string_value(var lex &Lexer, key Bool) String! {
	quote := advance(lex)
	multiline := open_multiline(lex, quote, key)

	if not multiline {
		text := plain_string(lex, quote)
		if text != null { return ok(text) }
	}

	return scan_string(lex, quote, multiline)
}

// A bare key at the cursor.
fn bare_key(var lex &Lexer) String! {
	start := cursor(lex)
	var end = start
	while bare_key_byte(byte_at(lex.data, end)) { end += 1 }
	if end == start { return error(invalid(lex, "expected key")) }

	lex.pos = end
	return ok(slice_text(lex, start, end))
}

// A dotted key path such as `a."b".c`.
export fn key_path(var lex &Lexer) List[String]! {
	var keys List[String] = []

	while true {
		space(lex, multiline: false)

		if peek(lex) == DOUBLE_QUOTE or peek(lex) == SINGLE_QUOTE {
			keys.append(string_value(lex, key: true)?)
		} else {
			keys.append(bare_key(lex)?)
		}

		space(lex, multiline: false)
		if peek(lex) != DOT { return ok(keys) }

		advance(lex)
	}
}

export fn digits(text, alphabet &String) Bool {
	if text == "" { return false }

	var previous = false

	for c in text.split("") {
		if c == "_" {
			if not previous { return false }

			previous = false
		} else {
			if not alphabet.contains(c) { return false }

			previous = true
		}
	}

	return previous
}

fn decimal_digits(text &String) Bool {
	return digits(text, "0123456789")
}

fn decimal_part(text &String) Bool {
	if not decimal_digits(text) { return false }

	clean := text.replace("_", "")
	return clean == "0" or not clean.starts_with("0")
}

fn date_number(text &String, minimum, maximum Int) Bool {
	if not digits(text, "0123456789") or text.contains("_") { return false }
	if value := parse_int(text, 10) { return value >= minimum and value <= maximum }

	return false
}

fn date_shape(text &String) Bool {
	return (
		text.length() == 10 and text.scalar_length() == 10 and text.view(4, 5) == "-"
		and text.view(7, 8) == "-"
	)
}

export fn date_valid(text &String) Bool {
	if not date_shape(text) { return false }

	year := text.slice(0, 4)
	month := text.slice(5, 7)
	day := text.slice(8, 10)
	if not date_number(year, 0, 9999) or not date_number(month, 1, 12) {
		return false
	}

	maximum := days_in_month(year.parse_int() or 0, month.parse_int() or 0)
	return date_number(day, 1, maximum)
}

fn time_shape(text &String) Bool {
	return (
		text.length() >= 8 and text.scalar_length() == text.length()
		and text.view(2, 3) == ":" and text.view(5, 6) == ":"
	)
}

fn time_valid(text &String) Bool {
	if not time_shape(text) { return false }
	if not date_number(text.slice(0, 2), 0, 23) { return false }
	if not date_number(text.slice(3, 5), 0, 59) { return false }
	if not date_number(text.slice(6, 8), 0, 60) { return false }
	if text.length() == 8 { return true }

	fraction := text.slice(9, text.length())
	return (
		text.view(8, 9) == "." and decimal_digits(fraction)
		and not fraction.contains("_")
	)
}

fn zone_valid(zone &String) Bool {
	if zone.length() != 5 or zone.view(2, 3) != ":" { return false }
	if not date_number(zone.slice(0, 2), 0, 23) { return false }

	return date_number(zone.slice(3, 5), 0, 59)
}

// A time of day with an optional `Z` or numeric offset.
fn zoned_time_valid(rest &String) Bool {
	if rest.ends_with("Z") or rest.ends_with("z") {
		return time_valid(rest.slice(0, rest.length() - 1))
	}
	if not rest.contains("+") and not rest.contains("-") { return time_valid(rest) }

	index := rest.index_of("+") or rest.index_of("-") or 0
	if not zone_valid(rest.slice(index + 1, rest.length())) { return false }

	return time_valid(rest.slice(0, index))
}

export fn datetime_valid(text &String) Bool {
	if date_valid(text) or time_valid(text) { return true }
	if (
		text.length() < 19 or text.scalar_length() != text.length()
		or not date_valid((text.slice(0, 10)))
	) {
		return false
	}

	separator := text.view(10, 11)
	if separator != "T" and separator != "t" and separator != " " { return false }

	return zoned_time_valid(text.slice(11, text.length()))
}

// The radix a `0x`, `0o` or `0b` prefix selects; 10 without one.
fn radix_of(clean &String) Int {
	if clean.starts_with("0x") { return 16 }
	if clean.starts_with("0o") { return 8 }
	if clean.starts_with("0b") { return 2 }

	return 10
}

fn alphabet_of(radix Int) String {
	if radix == 16 { return "0123456789abcdefABCDEF" }
	if radix == 8 { return "01234567" }
	if radix == 2 { return "01" }

	return "0123456789"
}

// A prefixed integer such as `0xFF`; `clean` has no sign, which these may not carry.
fn prefixed_int(lex &Lexer, clean &String, signed Bool, at UInt) TomlValue! {
	radix := radix_of(clean)
	body := clean.slice(2, clean.length())
	if signed or not digits(body, alphabet_of(radix)) {
		return error(invalid_at(lex, at, "invalid integer"))
	}
	if value := parse_int(body.replace("_", ""), radix) {
		return ok(TomlValue.IntValue(value))
	}

	return error(invalid_at(lex, at, "integer out of range"))
}

fn check_exponent(lex &Lexer, exponent &String, at UInt) Void! {
	var digits_text = exponent.clone()
	if digits_text.starts_with("+") or digits_text.starts_with("-") {
		digits_text = digits_text.slice(1, digits_text.length())
	}
	if not decimal_digits(digits_text) {
		return error(invalid_at(lex, at, "invalid exponent"))
	}
}

fn check_mantissa(lex &Lexer, mantissa &String, at UInt) Void! {
	fraction := mantissa.split(".")
	if fraction.length() > 2 or not decimal_part(fraction.first().clone() or "") {
		return error(invalid_at(lex, at, "invalid float"))
	}
	if fraction.length() == 2 and not decimal_digits(fraction[1]) {
		return error(invalid_at(lex, at, "invalid fraction"))
	}
}

// Checks the shape of a float token that is not `inf` or `nan`.
fn check_float(lex &Lexer, clean &String, at UInt) Void! {
	parts := clean.lower().split("e")
	if parts.length() > 2 { return error(invalid_at(lex, at, "invalid float")) }

	if parts.length() == 2 { check_exponent(lex, parts[1], at)? }
	return check_mantissa(lex, parts.first().clone() or "", at)
}

fn float_scalar(lex &Lexer, text, clean &String, at UInt) TomlValue! {
	if clean == "inf" {
		var infinity = -log(0.0)
		if text.starts_with("-") { infinity = -infinity }
		return ok(TomlValue.FloatValue(infinity))
	}

	if clean == "nan" { return ok(TomlValue.FloatValue(sqrt((-1.0)))) }

	check_float(lex, clean, at)?

	value := text.replace("_", "").parse_float()
	if value != null {
		return ok(TomlValue.FloatValue(value))
	}

	return error(invalid_at(lex, at, "float out of range"))
}

fn is_float_text(clean &String) Bool {
	return (
		clean == "inf" or clean == "nan" or clean.contains(".") or clean.contains("e")
		or clean.contains("E")
	)
}

// Bare words such as True, yes, or abc are not numbers, even when they contain an e.
fn number_start(clean &String) Bool {
	if clean == "inf" or clean == "nan" { return true }

	first := clean.scalar_at(0, -1)
	return ascii_digit(first)
}

fn decimal_int(lex &Lexer, text, clean &String, at UInt) TomlValue! {
	if not decimal_part(clean) { return error(invalid_at(lex, at, "invalid value")) }
	if value := parse_int(text.replace("_", ""), 10) {
		return ok(TomlValue.IntValue(value))
	}

	return error(invalid_at(lex, at, "integer out of range"))
}

// Classifies a bare token. Errors are reported at byte offset `at`.
export fn classify(lex &Lexer, text &String, at UInt) TomlValue! {
	if text == "true" { return ok(TomlValue.BoolValue(true)) }
	if text == "false" { return ok(TomlValue.BoolValue(false)) }
	if datetime_valid(text) { return ok(TomlValue.DateTimeValue(text.clone())) }

	signed := text.starts_with("+") or text.starts_with("-")
	clean := if signed {
		text.slice(1, text.length())
	} else {
		text.clone()
	}
	if radix_of(clean) != 10 { return prefixed_int(lex, clean, signed, at) }
	if not number_start(clean) { return error(invalid_at(lex, at, "invalid value")) }
	if is_float_text(clean) { return float_scalar(lex, text, clean, at) }

	return decimal_int(lex, text, clean, at)
}
