// Exact integer and float syntax checks for JSON numbers decoded into typed slots.

import (
	Bytes from "@std/bytes.ms",

	byte_is, digits_end, sign_end from "@std/internal/json/lex.ms",
)

// Marks a missing position; compared only with `==` and `!=`.
NO_POS UInt := 18446744073709551615

export type U64Res {
	ok, neg Bool
	mag UInt64
}

export type I64Res {
	ok Bool
	val Int
}

export fn parse_u64_span(s &String) U64Res {
	raw := s.view_bytes()
	n := raw.length()
	var i UInt = 0
	var neg = false

	if i < n {
		c0 := raw.get(i).to_int()

		if c0 == 43 or c0 == 45 {
			neg = c0 == 45
			i += 1
		}
	}

	if i == n { return U64Res(ok: false, neg: false, mag: 0) }

	max_u UInt64 := 18446744073709551615
	ten UInt64 := 10
	var v UInt64 = 0

	while i < n {
		c := raw.get(i).to_int()
		if c < 48 or c > 57 { return U64Res(ok: false, neg: false, mag: 0) }

		d := (c - 48).to_uint64() or 0
		if v > (max_u - d) / ten { return U64Res(ok: false, neg: false, mag: 0) }

		v = v * ten + d
		i += 1
	}

	return U64Res(ok: true, neg: neg, mag: v)
}

export fn parse_i64_span(s &String) I64Res {
	r := parse_u64_span(s)
	if not r.ok { return I64Res(ok: false, val: 0) }

	max_pos UInt64 := 9223372036854775807
	min_mag UInt64 := 9223372036854775808
	lim := if r.neg { min_mag } else { max_pos }
	if r.mag > lim { return I64Res(ok: false, val: 0) }

	if r.neg {
		if r.mag == min_mag { return I64Res(ok: true, val: -9223372036854775807 - 1) }
		return I64Res(ok: true, val: -(r.mag.to_int() or 0))
	}

	return I64Res(ok: true, val: r.mag.to_int() or 0)
}

// The index after a valid exponent starting at `i`, `i` when there is none, or `NO_POS`
// when an exponent marker has no digits.
fn exponent_end(raw &Bytes, n, i UInt) UInt {
	if not (byte_is(raw, n, i, 101) or byte_is(raw, n, i, 69)) { return i }

	s := sign_end(raw, n, i + 1)
	e := digits_end(raw, n, s)
	return if e > s { e } else { NO_POS }
}

// Whether `s` is `[+-]digits[.digits][e[+-]digits]` with at least one mantissa digit.
export fn valid_float_text(s &String) Bool {
	raw := s.view_bytes()
	n := raw.length()
	start := sign_end(raw, n, 0)
	int_end := digits_end(raw, n, start)
	var j = int_end
	var frac UInt = 0

	if byte_is(raw, n, j, 46) {
		j = digits_end(raw, n, j + 1)
		frac = j - int_end - 1
	}

	if int_end - start + frac == 0 { return false }

	return exponent_end(raw, n, j) == n
}
