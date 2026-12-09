// Byte-level lexing for the TOML parser (`@std/data/toml.ms`): the cursor over the
// document, error positions, whitespace and comments, strings, and key paths.
import (
	Bytes from "@std/bytes.ms",
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",
)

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
	pos Int
}

// The byte at `pos` as an Int, or -1 past either end of the document.
export fn byte_at(data Bytes, pos Int) Int {
	if pos < 0 or pos >= data.length() { return -1 }
	return data.get(pos).to_int()
}

// The cursor as its own value, which stays valid while the lexer moves.
export fn cursor(lex Lexer) Int {
	return lex.pos
}

// The byte at the cursor, or -1 at the end of the document.
export fn peek(lex Lexer) Int {
	return byte_at(lex.data, lex.pos)
}

export fn ahead(lex Lexer, offset Int) Int {
	return byte_at(lex.data, lex.pos + offset)
}

// Consumes one byte and returns it, or returns -1 without moving at the end.
export fn advance(var lex Lexer) Int {
	b := byte_at(lex.data, lex.pos)
	if b >= 0 { lex.pos += 1 }
	return b
}

// The 1-based line and scalar column of the byte offset.
export fn locate(data Bytes, pos Int) List[Int] {
	var line = 1
	var column = 1

	for index in 0..pos {
		b := data.get(index).to_int()

		if b == NEWLINE {
			line += 1
			column = 1
		} else if b < 128 or b >= 192 {
			column += 1
		}
	}

	return [line, column]
}

// A malformed-input error at a one-based source position.
export fn toml_invalid(line, column Int, reason String) Error {
	return Error(
		f"TOML {line}:{column}: {reason}", kind: "EBADMSG",
		details: {"line": line.to_string(), "column": column.to_string()}
	)
}

export fn invalid_at(lex Lexer, pos Int, reason String) Error {
	place := locate(lex.data, pos)
	return toml_invalid(line: place[0], column: place[1], reason: reason)
}

export fn invalid(lex Lexer, reason String) Error {
	return invalid_at(lex, lex.pos, reason)
}

// The text between two byte offsets of the document.
export fn slice_text(lex Lexer, start, end Int) String {
	return lex.data.decode_utf8_range(start, end) or ""
}

// Skips blanks, and in multiline mode also newlines and comments.
export fn space(var lex Lexer, multiline Bool) Void {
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

export fn hex_digit(b Int) Bool {
	return (b >= 48 and b <= 57) or (b >= 65 and b <= 70) or (b >= 97 and b <= 102)
}

export fn bare_key_byte(b Int) Bool {
	return (
		(b >= 97 and b <= 122) or (b >= 65 and b <= 90) or (b >= 48 and b <= 57)
		or b == 95 or b == 45
	)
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
fn open_multiline(var lex Lexer, quote Int, key Bool) Bool {
	if key or peek(lex) != quote or ahead(lex, 1) != quote { return false }

	advance(lex)
	advance(lex)
	if peek(lex) == NEWLINE { advance(lex) }
	return true
}

// A single-line string without escapes is one slice of the document; null when the
// string needs the general scanner.
fn plain_string(var lex Lexer, quote Int) String? {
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
fn closing_quotes(var lex Lexer, quote Int, multiline Bool) String? {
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
fn skip_line_continuation(var lex Lexer) Void! {
	while peek(lex) == SPACE or peek(lex) == TAB { advance(lex) }
	if advance(lex) != NEWLINE {
		return error(invalid(lex, "expected escaped newline"))
	}

	while blank_or_newline(peek(lex)) { advance(lex) }
}

fn unicode_escape(var lex Lexer, count Int) String! {
	digits_start := cursor(lex)
	for ignored in 0..count {
		if not hex_digit(advance(lex)) {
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
fn escape(var lex Lexer, multiline Bool) String! {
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
fn scan_string(var lex Lexer, quote Int, multiline Bool) String! {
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
export fn string_value(var lex Lexer, key Bool) String! {
	quote := advance(lex)
	multiline := open_multiline(lex, quote, key)

	if not multiline {
		text := plain_string(lex, quote)
		if text != null { return ok(text) }
	}

	return scan_string(lex, quote, multiline)
}

// A bare key at the cursor.
fn bare_key(var lex Lexer) String! {
	start := cursor(lex)
	var end = start
	while bare_key_byte(byte_at(lex.data, end)) { end += 1 }
	if end == start { return error(invalid(lex, "expected key")) }

	lex.pos = end
	return ok(slice_text(lex, start, end))
}

// A dotted key path such as `a."b".c`.
export fn key_path(var lex Lexer) List[String]! {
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
