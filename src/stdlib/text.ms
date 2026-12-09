import (
	Bytes from "@std/bytes.ms",
	ReadStream from "@std/io/io.ms",
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",

	invalid_input from "@std/internal/errors.ms",
)

/*
Conversions between text and quoted literals, plus scalar streaming.
Scalar classification lives in `@std/unicode.ms`; whole-string operations such as `parse_bool`,
`fields_by`, `trim_chars` and `title` are methods on String.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import quote from "@std/text.ms"
print(quote("a\tb"))           // a double-quoted literal with the escape written out
```
*/

/*
Quotes text as a double-quoted literal, using the escapes of Manuscript string literals.
Printable Unicode stays as is; controls, bidi controls and U+2028/U+2029 become `\u{..}`.
Braces stay as they are, because plain `"..."` text never interpolates. The result is valid source text for the same string.
*/
export fn quote(text String) String {
	return quote_with(text, false)
}

// Like `quote`, but every non-ASCII scalar is written as `\u{..}`, so the result is
// pure ASCII.
export fn quote_ascii(text String) String {
	return quote_with(text, true)
}

// Bytes in the UTF-8 encoding of scalar `c`.
fn encoded_width(c Int) UInt {
	if c < 128 { return 1 }
	if c < 2048 { return 2 }
	if c < 65536 { return 3 }

	return 4
}

// Whether `c` is written as `\u{..}`: controls, bidi controls, U+2028 and U+2029, and
// every non-ASCII scalar when `ascii_only`.
fn needs_hex_escape(c Int, ascii_only Bool) Bool {
	if c < 32 or (c >= 127 and c <= 159) { return true }
	if (c >= 8232 and c <= 8238) or (c >= 8294 and c <= 8297) { return true }

	return ascii_only and c > 127
}

// The escape written for scalar `c`, or null when it is written as is.
fn quote_escape(c Int, ascii_only Bool) String? {
	if c == 34 { return "\\\"" }
	if c == 92 { return "\\\\" }
	if c == 10 { return "\\n" }
	if c == 13 { return "\\r" }
	if c == 9 { return "\\t" }
	if needs_hex_escape(c, ascii_only) { return "\\u{" + c.to_hex() + "}" }

	return null
}

fn quote_with(text String, ascii_only Bool) String {
	var out = "\""
	var run_start UInt = 0
	var i UInt = 0
	total := text.length()

	while i < total {
		c := text.scalar_at(i)
		width := encoded_width(c)
		escape := quote_escape(c, ascii_only)

		if escape != null {
			if i > run_start { out += text.view(run_start, i) }
			out += escape
			run_start = i + width
		}

		i += width
	}

	if total > run_start { out += text.view(run_start, total) }
	out += "\""
	return out
}

// The scalar a `\x` escape of one character stands for, or -1 when `e` is not one.
fn simple_escape(e Int) Int {
	if e == 110 { return 10 }
	if e == 114 { return 13 }
	if e == 116 { return 9 }
	if e == 48 { return 0 }
	if e == 34 or e == 92 or e == 123 or e == 125 { return e }

	return -1
}

fn is_hex_digit(c Int) Bool {
	return (c >= 48 and c <= 57) or (c >= 65 and c <= 70) or (c >= 97 and c <= 102)
}

// The value of a `\u{hex}` escape and where the text continues after it.
type UnicodeEscape {
	value Int
	next UInt
}

// Reads the 1 to 6 hex digits at `from` up to the closing `}` before `end`.
fn unicode_escape(cs List[Int], from, end UInt) UnicodeEscape! {
	var j = from
	var hex = List[Int]()

	while j < end and cs[j] != 125 {
		if hex.length() == 6 or not is_hex_digit(cs[j]) {
			return error(invalid_input())
		}

		hex.append(cs[j])
		j += 1
	}

	if j >= end or hex.is_empty() { return error(invalid_input()) }

	value := parse_int(from_scalars(hex)?, 16)
	if value.is_error() { return error(invalid_input()) }

	return ok(UnicodeEscape(value: value.get_or(0), next: j + 1))
}

// Reads the escape whose backslash is at `at`, before the closing quote at `end`.
fn read_escape(cs List[Int], at, end UInt) UnicodeEscape! {
	if at + 1 >= end { return error(invalid_input()) }

	simple := simple_escape(cs[at + 1])
	if simple >= 0 { return ok(UnicodeEscape(value: simple, next: at + 2)) }
	if cs[at + 1] != 117 or at + 2 >= end or cs[at + 2] != 123 {
		return error(invalid_input())
	}

	return unicode_escape(cs, at + 3, end)
}

/*
Reverses `quote`: reads a double-quoted literal and returns its text.
Supported escapes are `\"`, `\\`, `\n`, `\r`, `\t`, `\0`, `\u{hex}` with 1 to 6 hexadecimal digits,
and `\{` and `\}` (the escaped braces of `f"..."` text, which `quote` never writes).
Any other escape, or text that is not fully quoted, returns `EINVAL`.
*/
export fn unquote(text String) String! {
	cs := text.scalar_values()
	if cs.length() < 2 or cs[0] != 34 or cs[cs.length() - 1] != 34 {
		return error(invalid_input())
	}

	var out = List[Int]()
	var i UInt = 1
	end := cs.length() - 1

	while i < end {
		c := cs[i]
		if c == 34 { return error(invalid_input()) }

		if c != 92 {
			out.append(c)
			i += 1
			continue
		}

		escaped := read_escape(cs, i, end)?
		out.append(escaped.value)
		i = escaped.next
	}

	return from_scalars(out)
}

// Reads a string's scalars one at a time, decoding its UTF-8 bytes where it stands.
type ScalarSource {
	// The UTF-8 text, encoded once by `scalars`.
	bytes Bytes
	// Byte offset of the next scalar, always on a scalar boundary.
	at UInt
}

// The next scalar as a one-scalar String, or null at the end.
fn var ScalarSource.next() String?! {
	if self.at >= self.bytes.length() { return ok(null) }

	stop := self.at + scalar_width(self.bytes.get(self.at).to_int())
	scalar := self.bytes.decode_utf8_range(self.at, stop)
	self.at = stop
	return ok(scalar)
}

// Releases nothing; the bytes are owned by the source.
fn move ScalarSource.close() Void! {
	return ok()
}

// Bytes in the scalar a lead byte starts.
fn scalar_width(lead Int) UInt {
	if lead < 128 { return 1 }
	if lead < 224 { return 2 }
	if lead < 240 { return 3 }

	return 4
}

// A stream of the text's scalars, each as a one-scalar String. Unlike `get(index)`,
// which walks from the start every time, the stream decodes the next scalar where it
// stopped, so scanning long non-ASCII text is linear.
export fn scalars(text String) ReadStream[String] {
	return ReadStream[String](ScalarSource(text.to_bytes(), 0))
}
