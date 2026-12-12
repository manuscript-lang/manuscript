// Lexer UTF-8 decoding, rune quoting, and character-hint helpers
// (port of src/compiler/syntax/lex_scan.c and lex_layout.c).
import Bytes, BytesBuilder from "@std/bytes.ms"

export NO_BITWISE_HINT String := "there are no bitwise operators; call bit_and, bit_or, bit_xor, bit_not, shift_left or shift_right from @std/math/math.ms"
export COMMENT_CR String := "lone carriage returns are not allowed in comments; use line endings of LF or CRLF"
export COMMENT_BIDI String := "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in comments because they can make source display differently from how it is read; remove the character"
export TEXT_BIDI String := "bidirectional text controls (U+202A..U+202E, U+2066..U+2069) are not allowed in text because they can make source display differently from how it is read; write the escape instead, e.g. \\u{202E}"
export BRACE_HINT String := "'{' starts an interpolation in f\"...\" text; write \\{ and \\} for literal braces, or drop the f"
export TEXT_UNMATCHED_BRACE String := "an unmatched closing brace must be escaped in f\"...\" text; write \\} for a literal brace (and \\{ for the opening brace), or drop the f so braces are plain"
export TEXT_PLAIN_BRACE String := "braces are plain characters in \"...\" text, so write { and } without a backslash; only f\"...\" text interpolates and escapes them"

export fn lex_character_hint(b UInt8) String {
	if b == 59 {
		return "; Manuscript ends a statement at the end of the line, so remove the semicolon"
	}
	if b == 39 { return "; text uses double quotes, e.g. \"text\"" }
	if b == 33 { return "; write 'not x' for negation and '!=' for inequality" }
	if b == 96 { return "; text uses double quotes with {expression} interpolation" }
	if b == 35 { return "; comments start with '//' (or '/* */' for a block)" }
	if b == 94 or b == 126 { return f"; {NO_BITWISE_HINT}" }
	if b == 36 or b == 64 or b == 92 {
		return "; this character is not part of Manuscript's syntax outside text"
	}

	return "; this character is not part of Manuscript's syntax"
}

export fn lex_closer_of(open UInt8) UInt8 {
	if open == 40 { return 41 }
	if open == 91 { return 93 }

	return 125
}

export fn ascii_char(b UInt8) String {
	if b == 40 { return "(" }
	if b == 41 { return ")" }
	if b == 91 { return "[" }
	if b == 93 { return "]" }
	if b == 123 { return "{" }

	return "}"
}

export fn hex_digit_value(b UInt8) Int {
	if b >= 48 and b <= 57 { return b.to_int() - 48 }
	if b >= 65 and b <= 70 { return b.to_int() - 55 }
	if b >= 97 and b <= 102 { return b.to_int() - 87 }

	return -1
}

fn to_hex_lower(val Int) String {
	if val == 0 { return "0" }

	digits := "0123456789abcdef"
	var rev = List[String]()
	var v = val

	while v > 0 {
		d := v % 16
		rev.append(digits.slice(d.to_uint64_wrapping(), (d + 1).to_uint64_wrapping()))
		v /= 16
	}

	var out = ""
	var k = rev.length().to_int_wrapping() - 1

	while k >= 0 {
		out = f"{out}{rev[k]}"
		k -= 1
	}

	return out
}

export fn is_bidi_control(bytes &Bytes, i Int) Bool {
	if i + 3 > bytes.length().to_int_wrapping() { return false }

	b0 := bytes.get(i.to_uint64_wrapping())
	b1 := bytes.get((i + 1).to_uint64_wrapping())
	b2 := bytes.get((i + 2).to_uint64_wrapping())
	if b0 != 226 { return false }
	if b1 == 128 and b2 >= 170 and b2 <= 174 { return true }
	if b1 == 129 and b2 >= 166 and b2 <= 169 { return true }

	return false
}

// Returns the byte offset of the first invalid UTF-8 byte, or bytes.length() if valid.
export fn utf8_invalid_at(bytes &Bytes) Int {
	n := bytes.length()
	var i = 0

	while i < n.to_int_wrapping() {
		b0 := bytes.get(i.to_uint64_wrapping()).to_int()

		if b0 < 128 {
			i += 1
			continue
		}

		if b0 >= 194 and b0 <= 223 {
			if i + 1 >= n.to_int_wrapping() { return i }

			b1 := bytes.get((i + 1).to_uint64_wrapping()).to_int()
			if b1 < 128 or b1 > 191 { return i }

			i += 2
			continue
		}

		if b0 >= 224 and b0 <= 239 {
			if i + 2 >= n.to_int_wrapping() { return i }

			b1 := bytes.get((i + 1).to_uint64_wrapping()).to_int()
			b2 := bytes.get((i + 2).to_uint64_wrapping()).to_int()
			if b1 < 128 or b1 > 191 or b2 < 128 or b2 > 191 { return i }
			if b0 == 224 and b1 < 160 { return i }
			if b0 == 237 and b1 >= 160 { return i }

			i += 3
			continue
		}

		if b0 >= 240 and b0 <= 244 {
			if i + 3 >= n.to_int_wrapping() { return i }

			b1 := bytes.get((i + 1).to_uint64_wrapping()).to_int()
			b2 := bytes.get((i + 2).to_uint64_wrapping()).to_int()
			b3 := bytes.get((i + 3).to_uint64_wrapping()).to_int()
			if b1 < 128 or b1 > 191 or b2 < 128 or b2 > 191 or b3 < 128 or b3 > 191 {
				return i
			}
			if b0 == 240 and b1 < 144 { return i }
			if b0 == 244 and b1 > 143 { return i }

			i += 4
			continue
		}

		return i
	}

	return n.to_int_wrapping()
}

export fn decode_utf8_scalar(bytes &Bytes, i Int) Int {
	n := bytes.length()
	if i >= n.to_int_wrapping() { return 0 }

	b0 := bytes.get(i.to_uint64_wrapping()).to_int()
	if b0 < 128 { return b0 }

	if b0 >= 194 and b0 <= 223 and i + 1 < n.to_int_wrapping() {
		b1 := bytes.get((i + 1).to_uint64_wrapping()).to_int()
		return (b0 - 192) * 64 + (b1 - 128)
	}

	if b0 >= 224 and b0 <= 239 and i + 2 < n.to_int_wrapping() {
		b1 := bytes.get((i + 1).to_uint64_wrapping()).to_int()
		b2 := bytes.get((i + 2).to_uint64_wrapping()).to_int()
		return (b0 - 224) * 4096 + (b1 - 128) * 64 + (b2 - 128)
	}

	if b0 >= 240 and b0 <= 244 and i + 3 < n.to_int_wrapping() {
		b1 := bytes.get((i + 1).to_uint64_wrapping()).to_int()
		b2 := bytes.get((i + 2).to_uint64_wrapping()).to_int()
		b3 := bytes.get((i + 3).to_uint64_wrapping()).to_int()
		return (b0 - 240) * 262144 + (b1 - 128) * 4096 + (b2 - 128) * 64 + (b3 - 128)
	}

	return 65533
}

fn utf8_width(b0 Int) Int {
	if b0 < 128 { return 1 }
	if b0 >= 194 and b0 <= 223 { return 2 }
	if b0 >= 224 and b0 <= 239 { return 3 }
	if b0 >= 240 and b0 <= 244 { return 4 }

	return 1
}

fn is_debug_escaped_scalar(scalar Int) Bool {
	if scalar < 32 or (scalar >= 127 and scalar <= 159) { return true }
	if scalar == 173 or scalar == 8203 or scalar == 8204 or scalar == 8205 {
		return true
	}
	if scalar >= 8234 and scalar <= 8238 { return true }
	if scalar >= 8294 and scalar <= 8297 { return true }
	if scalar == 65279 { return true }

	return false
}

// Formats a single byte or UTF-8 rune at `bytes[i]` in Rust `{:?}` style (`'x'`).
export fn quote_rune_at(bytes &Bytes, source &String, i Int) String {
	scalar := decode_utf8_scalar(bytes, i)
	if scalar == 0 { return "'\\0'" }
	if scalar == 9 { return "'\\t'" }
	if scalar == 13 { return "'\\r'" }
	if scalar == 10 { return "'\\n'" }
	if scalar == 92 { return "'\\\\'" }
	if scalar == 39 { return "'\\''" }

	if is_debug_escaped_scalar(scalar) {
		hex := to_hex_lower(scalar)
		return f"'\\u\{{hex}\}'"
	}

	w := utf8_width(bytes.get(i.to_uint64_wrapping()).to_int())
	end := i + w

	if end <= bytes.length().to_int_wrapping() {
		ch := source.view(i.to_uint64_wrapping(), end.to_uint64_wrapping())
		return f"'{ch}'"
	}

	return "'\\u{fffd}'"
}

export INVALID_UTF8 String := "source must be valid UTF-8; re-save the file with UTF-8 encoding"

// `s` with every invalid UTF-8 byte replaced by U+FFFD, by the rules `utf8_invalid_at`
// applies.
export fn lossy_utf8(s &Bytes) String {
	var out = BytesBuilder()
	var at = 0
	n := s.length()

	while at < n.to_int_wrapping() {
		rest := s.slice(at.to_uint64_wrapping(), n).get()
		bad := utf8_invalid_at(rest)
		out.append_bytes(rest.slice(0, bad.to_uint64_wrapping()).get())
		at += bad

		if bad < rest.length().to_int_wrapping() {
			out.append(239)
			out.append(191)
			out.append(189)
			at += 1
		}
	}

	return out.build().decode_utf8() or ""
}
