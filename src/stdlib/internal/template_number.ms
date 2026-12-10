import Bytes from "@std/bytes.ms"

// Exact JSON-number comparison without Float rounding: validated coefficient bytes and
// a small decimal-order offset. Only exponent-bearing comparisons need arbitrary signed
// decimal-order arithmetic.

export type ExactNumber {
	negative Bool
	coefficient Bytes
	first, end UInt
	offset Int
	exponent String
}

// Marks a missing position; compared only with `==` and `!=`.
NO_POS UInt := 18446744073709551615

fn unsigned_digits(text &String) String {
	chars := text.chars()
	var first UInt = 0
	while first < chars.length() and chars[first] == "0" { first += 1 }
	return if first == chars.length() {
		"0"
	} else {
		text.view(first, text.length()).clone()
	}
}

fn magnitude_compare(a, b &String) Int {
	if a.length() != b.length() { return if a.length() < b.length() { -1 } else { 1 } }
	return a.compare(b)
}

// The digit just before position `i`, or 0 at the start.
fn digit_before(chars &List[String], i UInt) Int {
	if i == 0 { return 0 }
	return chars[i - 1].parse_int() or 0
}

// Add or subtract unsigned decimal magnitudes. Subtraction requires a >= b.
fn magnitude_sum(a, b &String, subtract Bool) String {
	left := a.chars()
	right := b.chars()
	var i UInt = left.length()
	var j UInt = right.length()
	var carry = 0
	var out = ""

	while i > 0 or j > 0 {
		y := digit_before(right, j)
		var digit = digit_before(left, i) + (if subtract { -y } else { y }) + carry
		carry = 0

		if digit < 0 {
			digit += 10
			carry = -1
		} else if digit >= 10 {
			digit -= 10
			carry = 1
		}

		out += f"{digit}"
		if i > 0 { i -= 1 }
		if j > 0 { j -= 1 }
	}

	if carry > 0 { out += "1" }
	return unsigned_digits(out.reverse())
}

fn decimal_order(exponent &String, offset Int) String {
	if exponent == "0" { return f"{offset}" }

	negative := exponent.starts_with("-")
	magnitude := unsigned_digits(
		if negative or exponent.starts_with("+") {
			exponent.view(1, exponent.length()).clone()
		} else {
			exponent.clone()
		}
	)
	delta_text := f"{offset}"
	delta := if offset < 0 {
		delta_text.view(1, delta_text.length()).clone()
	} else {
		delta_text.clone()
	}
	var result = ""
	var result_negative = negative

	if negative == (offset < 0) {
		result = magnitude_sum(magnitude, delta, false)
	} else if magnitude_compare(magnitude, delta) >= 0 {
		result = magnitude_sum(magnitude, delta, true)
	} else {
		result = magnitude_sum(delta, magnitude, true)
		result_negative = offset < 0
	}

	return if result_negative and result != "0" { f"-{result}" } else { result }
}

fn order_compare(a, b &String) Int {
	an := a.starts_with("-")
	bn := b.starts_with("-")
	if an != bn { return if an { -1 } else { 1 } }

	comparison := magnitude_compare(
		if an { a.view(1, a.length()).clone() } else { a.clone() },
		if bn { b.view(1, b.length()).clone() } else { b.clone() }
	)
	return if an { -comparison } else { comparison }
}

fn number_digit(byte UInt8) Bool {
	return byte >= 48 and byte <= 57
}

fn digits_end(chars &Bytes, at UInt) UInt {
	var end = at
	while end < chars.length() and number_digit(chars.get(end)) { end += 1 }
	return end
}

// End of the integer part that starts at `start`, or `NO_POS` when it is not valid
// JSON.
fn integer_end(chars &Bytes, start UInt) UInt {
	first := chars.get(start)
	if first == 48 { return start + 1 }
	if first < 49 or first > 57 { return NO_POS }

	return digits_end(chars, start)
}

// End of the optional fraction at `at`, or `NO_POS` when a `.` has no digits.
fn fraction_end(chars &Bytes, at UInt) UInt {
	if at >= chars.length() or chars.get(at) != 46 { return at }

	end := digits_end(chars, at + 1)
	if end == at + 1 { return NO_POS }

	return end
}

// The exponent text after the coefficient that ends at `at` ("0" when absent), or null
// when what follows is not a valid exponent.
fn exponent_of(text &String, chars &Bytes, at UInt) String? {
	n := chars.length()
	if at == n { return "0" }
	if chars.get(at) != 101 and chars.get(at) != 69 { return null }

	start := at + 1
	var digits = start
	if digits < n and (chars.get(digits) == 43 or chars.get(digits) == 45) {
		digits += 1
	}

	end := digits_end(chars, digits)
	if end == digits or end != n { return null }

	return text.view(start, text.length()).clone()
}

// Where the significant coefficient digits begin, and how many leading zeros preceded.
type Lead {
	first, zeros UInt
}

fn leading(chars &Bytes, start, end UInt) Lead {
	var first = start
	var zeros UInt = 0

	while first < end {
		byte := chars.get(first)
		if byte != 48 and byte != 46 { break }

		if byte == 48 { zeros += 1 }
		first += 1
	}

	return Lead(first: first, zeros: zeros)
}

// Validates a JSON number while locating its coefficient and exponent. Raw
// NumberValue constructors need not have passed through the JSON parser.
export fn exact_number(text &String) ExactNumber? {
	chars := text.to_bytes()
	if chars.is_empty() { return null }

	negative := chars.get(0) == 45
	var start UInt = 0
	if negative { start = 1 }
	if start == chars.length() { return null }

	integer := integer_end(chars, start)
	if integer == NO_POS { return null }

	coefficient_end := fraction_end(chars, integer)
	if coefficient_end == NO_POS { return null }

	exponent := exponent_of(text, chars, coefficient_end)
	if exponent == null { return null }

	lead := leading(chars, start, coefficient_end)
	return ExactNumber(
		negative: negative and lead.first != coefficient_end, coefficient: chars,
		first: lead.first, end: coefficient_end,
		offset: ((integer - start).to_int() or 0) - (lead.zeros.to_int() or 0),
		exponent: exponent
	)
}

export fn sign_of(x, y Int) Int {
	if x < y { return -1 }
	return if x > y { 1 } else { 0 }
}

// Orders the decimal magnitude (position of the leading digit) of two nonzero numbers.
fn magnitude_order(a, b &ExactNumber) Int {
	if a.exponent == "0" and b.exponent == "0" { return sign_of(a.offset, b.offset) }
	return order_compare(
		decimal_order(a.exponent, a.offset), decimal_order(b.exponent, b.offset)
	)
}

export fn number_compare(a, b &ExactNumber) Int {
	if a.negative != b.negative { return if a.negative { -1 } else { 1 } }

	az := a.first == a.end
	bz := b.first == b.end
	if az or bz { return if az == bz { 0 } else if az { -1 } else { 1 } }

	var order = magnitude_order(a, b)
	if order == 0 { order = coefficient_compare(a, b) }
	return if a.negative { -order } else { order }
}

// Most unequal coefficients differ immediately. For a shared prefix, use the
// native string comparison instead of inspecting every byte in Manuscript.
fn coefficient_compare(a, b &ExactNumber) Int {
	x := a.coefficient.get(a.first)
	y := b.coefficient.get(b.first)
	if x != y { return if x < y { -1 } else { 1 } }

	return coefficient_text(a).compare(coefficient_text(b))
}

fn coefficient_text(number &ExactNumber) String {
	var end UInt = number.end

	while end > number.first + 1 {
		last := number.coefficient.get(end - 1)
		if last != 48 and last != 46 { break }

		end -= 1
	}

	// The lexical scan already validated ASCII; these byte ranges are UTF-8.
	return (number.coefficient.decode_utf8_range(number.first, end) or "").replace(
		".", ""
	)
}

// Common integer tokens compare directly without losing precision. Noncanonical
// or out-of-range text continues through the general exact-number path.
export fn exact_integer(text &String) Int? {
	integer := text.parse_int()
	if integer != null {
		if text == f"{integer}" or text == "-0" { return integer }
	}
	return null
}
