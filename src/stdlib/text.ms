import (
	Bytes from "@std/bytes.ms",
	ReadStream from "@std/io/io.ms",
	parse_int from "@std/math/math.ms",
	from_scalars from "@std/string.ms",
)

/*
Conversions between text and values: booleans, integers in any base, and quoted literals.
Scalar classification lives in `@std/unicode.ms`; whole-string operations such as `fields_by`,
`trim_chars` and `title` are methods on String.

<!-- manuscript-example: {"mode":"fragment","given":[]} -->
```manuscript
import quote from "@std/text.ms"
print(quote("a\tb"))           // a double-quoted literal with the escape written out
```
*/

// Parses a boolean after trimming whitespace and ignoring case. `true`, `t`, `1`,
// `yes` and `on` give true; `false`, `f`, `0`, `no` and `off` give false. Anything
// else is `null`.
export fn parse_bool(text String) Bool? {
	word := text.trim().lower()
	if word == "true" or word == "t" or word == "1" or word == "yes" or word == "on" { return true }
	if word == "false" or word == "f" or word == "0" or word == "no" or word == "off" { return false }

	return null
}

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

fn quote_with(text String, ascii_only Bool) String {
	var out = "\""
	var run_start = 0
	var i = 0
	total := text.length()

	while i < total {
		c := text.scalar_at(i)
		width := if c < 128 { 1 } else if c < 2048 { 2 } else if c < 65536 { 3 } else { 4 }

		if c == 34 {
			if i > run_start { out += text.view(run_start, i) }
			out += "\\\""
			run_start = i + width
		} else if c == 92 {
			if i > run_start { out += text.view(run_start, i) }
			out += "\\\\"
			run_start = i + width
		} else if c == 10 {
			if i > run_start { out += text.view(run_start, i) }
			out += "\\n"
			run_start = i + width
		} else if c == 13 {
			if i > run_start { out += text.view(run_start, i) }
			out += "\\r"
			run_start = i + width
		} else if c == 9 {
			if i > run_start { out += text.view(run_start, i) }
			out += "\\t"
			run_start = i + width
		} else if (
			c < 32
			or (c >= 127 and c <= 159)
			or c == 8232
			or c == 8233
			or (c >= 8234 and c <= 8238)
			or (c >= 8294 and c <= 8297)
			or (ascii_only and c > 127)
		) {
			if i > run_start { out += text.view(run_start, i) }
			out += "\\u{"
			out += c.to_hex()
			out += "}"
			run_start = i + width
		}

		i += width
	}

	if total > run_start { out += text.view(run_start, total) }
	out += "\""
	return out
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
		return error(Error("string: invalid input", kind: "EINVAL"))
	}

	var out = List[Int]()
	var i = 1
	end := cs.length() - 1

	while i < end {
		c := cs[i]
		if c == 34 { return error(Error("string: invalid input", kind: "EINVAL")) }

		if c != 92 {
			out.append(c)
			i += 1
		} else if i + 1 >= end {
			return error(Error("string: invalid input", kind: "EINVAL"))
		} else {
			e := cs[i + 1]
			i += 2

			if e == 110 {
				out.append(10)
			} else if e == 114 {
				out.append(13)
			} else if e == 116 {
				out.append(9)
			} else if e == 48 {
				out.append(0)
			} else if e == 34 or e == 92 or e == 123 or e == 125 {
				out.append(e)
			} else if e == 117 and i < end and cs[i] == 123 {
				var j = i + 1
				var hex = List[Int]()

				while j < end and cs[j] != 125 {
					digit := cs[j]
					if (
						hex.length() == 6
						or not (
							(digit >= 48 and digit <= 57)
							or (digit >= 65 and digit <= 70)
							or (
								digit >= 97
								and digit <= 102
							)
						)
					) {
						return error(Error("string: invalid input", kind: "EINVAL"))
					}

					hex.append(digit)
					j += 1
				}

				if j >= end or hex.is_empty() {
					return error(Error("string: invalid input", kind: "EINVAL"))
				}

				digits := from_scalars(hex)?
				value := parse_int(digits, 16)
				if value.is_error() {
					return error(Error("string: invalid input", kind: "EINVAL"))
				}

				out.append(value.get_or(0))
				i = j + 1
			} else {
				return error(Error("string: invalid input", kind: "EINVAL"))
			}
		}
	}

	return from_scalars(out)
}

// Reads a string's scalars one at a time, decoding its UTF-8 bytes where it stands.
type ScalarSource {
	// The UTF-8 text, encoded once by `scalars`.
	bytes Bytes
	// Byte offset of the next scalar, always on a scalar boundary.
	at Int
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
fn scalar_width(lead Int) Int {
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
