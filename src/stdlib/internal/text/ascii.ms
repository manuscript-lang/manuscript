// ASCII byte classes and conversions over byte codes, shared by the text parsers.

// Whether `c` is `0`-`9`.
export fn ascii_digit(c Int) Bool {
	return c >= 48 and c <= 57
}

// Whether `c` is `A`-`Z` or `a`-`z`.
export fn ascii_letter(c Int) Bool {
	return (c >= 65 and c <= 90) or (c >= 97 and c <= 122)
}

// Whether `c` is an ASCII digit or letter.
export fn ascii_alnum(c Int) Bool {
	return ascii_digit(c) or ascii_letter(c)
}

// Whether `c` is a space, tab, newline, vertical tab, form feed or carriage return.
export fn ascii_space(c Int) Bool {
	return c == 32 or (c >= 9 and c <= 13)
}

// Whether `c` is a hex digit of either case.
export fn ascii_hex(c Int) Bool {
	return hex_value(c) >= 0
}

// The value of hex digit `c`, or -1 when it is not one.
export fn hex_value(c Int) Int {
	if c >= 48 and c <= 57 { return c - 48 }
	if c >= 65 and c <= 70 { return c - 55 }
	if c >= 97 and c <= 102 { return c - 87 }

	return -1
}

// The lowercase hex digit for `v` in 0..16.
export fn hex_lower_char(v Int) UInt8 {
	return (if v < 10 { 48 + v } else { 87 + v }).to_uint8() or 0
}

// The uppercase hex digit for `v` in 0..16.
export fn hex_upper_char(v Int) UInt8 {
	return (if v < 10 { 48 + v } else { 55 + v }).to_uint8() or 0
}

// `c` with `A`-`Z` lowered.
export fn ascii_lower(c Int) Int {
	return if c >= 65 and c <= 90 { c + 32 } else { c }
}

// `c` with `a`-`z` raised.
export fn ascii_upper(c Int) Int {
	return if c >= 97 and c <= 122 { c - 32 } else { c }
}

// The value of `c` as a digit in bases up to 36 (`0`-`9`, then `a`-`z` either case),
// or 36 when it is not one.
export fn radix_digit(c Int) Int {
	if ascii_digit(c) { return c - 48 }
	if ascii_letter(c) { return ascii_lower(c) - 87 }

	return 36
}
