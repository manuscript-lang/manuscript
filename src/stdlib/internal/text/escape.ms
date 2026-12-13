import Bytes from "@std/bytes.ms"

// Whether `raw[i..]` starts U+2028 or U+2029, with `n` bytes in `raw`.
export fn is_line_separator(raw &Bytes, n, i UInt) Bool {
	if raw.get(i).to_int() != 0xE2 or i + 2 >= n { return false }
	if raw.get(i + 1).to_int() != 0x80 { return false }

	b2 := raw.get(i + 2).to_int()
	return b2 == 0xA8 or b2 == 0xA9
}

// The two-character escape of a control or quote byte, or "" when it has none.
export fn short_escape(c Int) String {
	return match c {
		34 => "\\\""
		92 => "\\\\"
		8 => "\\b"
		12 => "\\f"
		10 => "\\n"
		13 => "\\r"
		9 => "\\t"
		_ => ""
	}
}
