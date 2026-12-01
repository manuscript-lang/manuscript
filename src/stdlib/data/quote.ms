// Wraps text in double quotes and escapes it the way JSON does. A control character
// below U+0020 gets its short JSON escape where one exists, otherwise \uXXXX. U+007F is
// always escaped as \uXXXX. Pass `escape_c1: true` to escape U+0080 to U+009F too.
export fn quote_text(text String, escape_c1 Bool = false) String {
	bytes := text.view_bytes()
	n := bytes.length()
	var clean = true

	for i in 0..n {
		b := bytes.get(i).to_int()

		if (
			b < 32
			or b == 34
			or b == 92
			or b == 127
			or (
				escape_c1
				and b == 0xC2
				and i + 1 < n
				and bytes.get(i + 1).to_int() >= 0x80
				and bytes.get(i + 1).to_int() <= 0x9F
			)
		) {
			clean = false
			break
		}
	}

	if clean { return "\"".concat(text).concat("\"") }

	var result = ""
	result.reserve(n + 4)
	result += "\""

	for c in text.chars() {
		code := c.scalar_at(0)

		if c == "\"" {
			result += "\\\""
		} else if c == "\\" {
			result += "\\\\"
		} else if c == "\n" {
			result += "\\n"
		} else if c == "\t" {
			result += "\\t"
		} else if c == "\r" {
			result += "\\r"
		} else if code == 8 {
			result += "\\b"
		} else if code == 12 {
			result += "\\f"
		} else if (
			code < 32
			or code == 127
			or (escape_c1 and code >= 128 and code <= 159)
		) {
			result += "\\u"
			result += hex4(code)
		} else {
			result += c
		}
	}

	result += "\""
	return result
}

// Four lowercase hex digits for a code unit, zero padded.
fn hex4(code Int) String {
	return code.to_hex().pad_start(4, "0")
}
