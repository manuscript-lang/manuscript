import (
	from_scalars from "@std/string.ms",

	invalid_input from "@std/internal/runtime/errors.ms",
	hex_value from "@std/internal/text/ascii.ms",
	utf8_width from "@std/internal/text/utf8.ms",
)

/*
Conversions between text and quoted literals.
Scalar classification lives in `@std/unicode.ms`; whole-string operations such as `parse_bool`,
`fields_by`, `trim_chars` and `title` are methods on String.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import quote from "@std/text.ms"
print(quote("a\tb"))           // a double-quoted literal with the escape written out
```
*/

// Whether `c` is written as `\u{..}`: controls, bidi controls, U+2028 and U+2029, and
// every non-ASCII scalar when `ascii_only`.
fn needs_hex_escape(c Int, ascii_only Bool) Bool {
	if c < 32 or (c >= 127 and c <= 159) { return true }
	if (c >= 8232 and c <= 8238) or (c >= 8294 and c <= 8297) { return true }

	return ascii_only and c > 127
}

// The escape written for scalar `c`, or null when it is written as is.
fn quote_escape(c Int, ascii_only Bool) String? {
	return match c {
		34 => "\\\""
		92 => "\\\\"
		10 => "\\n"
		13 => "\\r"
		9 => "\\t"
		_ => if needs_hex_escape(c, ascii_only) { "\\u{" + c.to_hex() + "}" } else { null }
	}
}

/*
Quotes text as a double-quoted literal, using the escapes of Manuscript string literals.
Printable Unicode stays as is unless `ascii_only`, which writes every non-ASCII scalar as
`\u{..}`; controls, bidi controls and U+2028/U+2029 always become `\u{..}`. Braces stay as
they are, because plain `"..."` text never interpolates. The result is valid source text for
the same string.
*/
export fn quote(text &String, ascii_only Bool = false) String {
	var out = "\""
	var run_start UInt = 0
	var i UInt = 0
	total := text.length()

	while i < total {
		c := text.scalar_at(i)
		width := utf8_width(c)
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

// The scalar a `\x` escape of one character stands for, or null when `e` is not one.
fn simple_escape(e Int) Int? {
	return match e {
		110 => 10
		114 => 13
		116 => 9
		48 => 0
		34 => e
		92 => e
		123 => e
		125 => e
		_ => null
	}
}

// The value of a `\u{hex}` escape and where the text continues after it.
type UnicodeEscape {
	value Int
	next UInt
}

// Reads the 1 to 6 hex digits at `from` up to the closing `}` before `end`.
fn unicode_escape(cs &List[Int], from, end UInt) UnicodeEscape! {
	var j = from
	var value = 0

	while j < end and cs[j] != 125 {
		b := cs[j].to_uint8()
		if b == null { return error(invalid_input()) }

		digit := hex_value(b)
		if j - from == 6 or digit < 0 { return error(invalid_input()) }

		value = value * 16 + digit
		j += 1
	}

	if j >= end or j == from { return error(invalid_input()) }

	return ok(UnicodeEscape(value: value, next: j + 1))
}

// Reads the escape whose backslash is at `at`, before the closing quote at `end`.
fn read_escape(cs &List[Int], at, end UInt) UnicodeEscape! {
	if at + 1 >= end { return error(invalid_input()) }

	simple := simple_escape(cs[at + 1])
	if simple != null { return ok(UnicodeEscape(value: simple, next: at + 2)) }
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
export fn unquote(text &String) String! {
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
