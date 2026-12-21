// ms: allow_effect ffi

import (
	BigInt, big_int_of_int, infinity from "@std/math/math.ms",

	msrt_post_fault, msstd_big_from_u128, msstd_big_to_u128, msstd_decimal_from_int,
	msstd_decimal_make, msstd_decimal_parse,
	msstd_decimal_parts from "@std/internal/abi/runtime.ms",
	clamped, greater, invalid_data, invalid_input, lesser, out_of_range,
	signed from "@std/internal/runtime/errors.ms",
)

// How a Decimal rounds to a multiple of the requested power of ten.
export enum RoundingMode {
	HalfEven  // Nearest value; an exact tie chooses the even coefficient.
	HalfAwayFromZero  // Nearest value; an exact tie rounds away from zero.
	TowardZero  // Discards the fractional coefficient toward zero.
	Floor  // Rounds toward negative infinity.
	Ceil  // Rounds toward positive infinity.
}

// An exact decimal value. Conversions are explicit because binary floats may round.
export extern type Decimal

// Returns an independent copy of this value.
fn Decimal.clone() Decimal {
	return self
}

// Returns the exact sum, rounded half to even at 34 digits; the `+` operator.
fn Decimal.add(other Decimal) Decimal {
	return msstd_decimal_add(self, other)
}

// Returns the exact difference, rounded half to even at 34 digits; the `-` operator.
fn Decimal.subtract(other Decimal) Decimal {
	return msstd_decimal_subtract(self, other)
}

// Returns the exact product, rounded half to even at 34 digits; the `*` operator.
fn Decimal.multiply(other Decimal) Decimal {
	return msstd_decimal_multiply(self, other)
}

// Returns the quotient rounded half to even at 34 digits; the `/` operator. A zero
// divisor is a programming fault.
fn Decimal.divide(other Decimal) Decimal {
	return msstd_decimal_divide(self, other)
}

// Returns this value with its sign flipped; the unary `-` operator.
fn Decimal.negate() Decimal {
	return msstd_decimal_negate(self)
}

// Returns -1, 0 or 1 as this value is less than, equal to or greater than `other`;
// trailing zeros do not matter.
fn Decimal.compare(other Decimal) Int {
	return msstd_decimal_compare(self, other)
}

// Returns the text of this value without trailing zeros: `1.2` for `1.20`. Plain digits
// are used for moderate magnitudes and exponent notation such as `1e+21` or `1e-7` for
// very large or small ones. Use `to_fixed` for a fixed number of fractional digits.
fn Decimal.to_string() String {
	return msstd_decimal_to_string(self)
}

// Returns the lesser of this value and `other`, or this value when they compare
// equal.
fn Decimal.min(other Decimal) Decimal {
	return lesser(self, other)
}

// Returns the greater of this value and `other`, or this value when they compare
// equal.
fn Decimal.max(other Decimal) Decimal {
	return greater(self, other)
}

// Returns this value limited to `low` through `high`; `low` greater than `high` is
// a programming fault.
fn Decimal.clamp(low, high Decimal) Decimal {
	return clamped(self, low, high)
}

// Converts to the nearest Float, which can lose precision because binary floats
// cannot represent most decimal fractions exactly. Returns null when the value is
// beyond the Float range.
fn Decimal.to_float() Float? {
	value := msstd_decimal_to_float(self)
	if value.is_finite() { return value }

	return null
}

// Discards the fractional part toward zero and returns the integer, so -2.9 gives
// -2. Returns null when the integer part does not fit in Int.
fn Decimal.truncate_to_int() Int? {
	return msstd_decimal_truncate_to_int(self)
}

/*
Rounds exactly to a multiple of `10^-places`, without converting to Float.
`places` ranges from -6144 through 6176; negative places round to tens, hundreds and so on.
Invalid places return EINVAL; an unrepresentable result returns ERANGE.
An omitted or `null` mode selects HalfEven. The result keeps no trailing zeros, so use `to_fixed` to format a fixed number of digits.
*/
fn Decimal.round(places Int, mode RoundingMode?) Decimal! {
	return msstd_decimal_round(self, places, mode)
}

/*
Rounds exactly and formats in plain decimal notation with exactly `digits` fractional digits, keeping trailing zeros.
`digits` ranges from 0 through 6176; any other value returns EINVAL.
An omitted or `null` mode selects HalfEven. A result that rounds to zero has no minus sign.
*/
fn Decimal.to_fixed(digits UInt, mode RoundingMode?) String! {
	return msstd_decimal_to_fixed(self, digits, mode)
}

/*
Parses decimal text exactly: an optional sign, digits with an optional fraction (digits on both sides of the point), and
an optional exponent, as in `19.99`, `-0.5` or `1e3` (the `d` literal without its suffix).
Text that is empty, malformed, has more than 34 significant digits, or has an exponent out of range returns EBADMSG, as `parse_big_int` does.
Nothing is rounded.
*/
export fn parse_decimal(text &String) Decimal! {
	return decimal_parse(text)
}

type Pair128 {
	lo UInt64
	hi Int
}

fn neg128(lo UInt64, hi Int) Pair128 {
	if lo == 0 { return Pair128(0, -hi) }
	return Pair128((~lo) + 1, ~hi)
}

fn msstd_decimal_negate(value Decimal) Decimal {
	var lo UInt64 = 0
	var hi = 0
	var exp = 0
	msstd_decimal_parts(value, lo, hi, exp)
	if lo == 0 and hi == 0 { return msstd_decimal_make(0, 0, 0) }

	n128 := neg128(lo, hi)
	return msstd_decimal_make(n128.lo, n128.hi, exp)
}

// A coefficient and its exponent.
type Scaled {
	coeff BigInt
	exp Int
}

fn decimal_split(value Decimal) Scaled {
	var lo UInt64 = 0
	var hi = 0
	var e = 0
	msstd_decimal_parts(value, lo, hi, e)
	if lo == 0 and hi == 0 { return Scaled(coeff: big_int_of_int(0), exp: e) }

	neg := hi < 0
	mag := if neg { neg128(lo, hi) } else { Pair128(lo, hi) }
	return Scaled(
		coeff: msstd_big_from_u128(mag.lo, mag.hi.to_uint64_wrapping(), neg), exp: e
	)
}

// Encodes the nonnegative `trimmed` coefficient, negated when `neg`, with exponent
// `exp`.
fn pack_coeff(hold trimmed &BigInt, neg Bool, exp Int) Decimal? {
	var mlo UInt64 = 0
	var mhi = 0
	msstd_big_to_u128(trimmed, mlo, mhi)

	if neg {
		n128 := neg128(mlo, mhi)
		return msstd_decimal_make(n128.lo, n128.hi, exp)
	}

	return msstd_decimal_make(mlo, mhi, exp)
}

fn decimal_from_big(hold coeff &BigInt, exp Int) Decimal? {
	s := coeff.sign()
	if s == 0 { return msstd_decimal_make(0, 0, 0) }

	raw := coeff.abs().to_string()
	rb := raw.view_bytes()
	var n = rb.length()
	var tz = 0

	while n > 1 and rb[n - 1] == b'0' {
		n -= 1
		tz += 1
	}

	cur_exp := exp + tz
	if signed(n) > DEC_DIGITS or cur_exp < DEC_MIN_Q or cur_exp + signed(n) - 1 > 6144 {
		return null
	}

	trimmed := if tz > 0 { coeff.abs() / pow10(tz) } else { coeff.abs() }
	return pack_coeff(trimmed, s < 0, cur_exp)
}

DEC_DIGITS := 34
DEC_MIN_Q := -6176

// `dig` (`n` digits, no trailing zeros) as a plain decimal with adjusted exponent
// `adj_exp`.
fn plain_notation(prefix, dig &String, n UInt, adj_exp Int) String {
	pt := adj_exp + 1
	if pt <= 0 { return prefix + "0." + "0".repeat((-pt).to_uint64() or 0) + dig }

	point := pt.to_uint64() or 0
	if point >= n { return prefix + dig + "0".repeat(point - n) }

	return prefix + dig.slice(0, point) + "." + dig.slice(point, n)
}

fn msstd_decimal_to_string(value Decimal) String {
	sp := decimal_split(value)
	s := sp.coeff.sign()
	if s == 0 { return "0" }

	raw := sp.coeff.abs().to_string()
	adj_exp := sp.exp + signed(raw.length()) - 1
	raw_bytes := raw.view_bytes()
	var n = raw.length()
	while n > 1 and raw_bytes[n - 1] == b'0' { n -= 1 }

	dig := raw.slice(0, n)
	prefix := if s < 0 { "-" } else { "" }
	if adj_exp >= -6 and adj_exp <= 20 {
		return plain_notation(prefix, dig, n, adj_exp)
	}

	mant := if n > 1 { dig.slice(0, 1) + "." + dig.slice(1, n) } else { dig }
	es := if adj_exp >= 0 { "+" } else { "" }
	return f"{prefix}{mant}e{es}{adj_exp}"
}

// Zero with the sign of `s`, or an infinity when `infinite`.
fn saturated(s Int, infinite Bool) Float {
	if infinite { return if s < 0 { -infinity } else { infinity } }
	return if s < 0 { -0.0 } else { 0.0 }
}

fn msstd_decimal_to_float(value Decimal) Float {
	sp := decimal_split(value)
	s := sp.coeff.sign()
	if s == 0 { return 0.0 }

	raw := sp.coeff.abs().to_string()
	adj := sp.exp + signed(raw.length()) - 1
	if adj > 309 { return saturated(s, true) }
	if adj < -325 { return saturated(s, false) }

	prefix := if s < 0 { "-" } else { "" }
	f := f"{prefix}{raw}e{sp.exp}".parse_float()
	if f != null { return f }

	return saturated(s, adj >= 0)
}

fn msstd_decimal_compare(left, right Decimal) Int {
	a := decimal_split(left)
	b := decimal_split(right)
	sa := a.coeff.sign()
	sb := b.coeff.sign()
	if a.exp == b.exp or sa != sb or sa == 0 or sb == 0 {
		return a.coeff.compare(b.coeff)
	}

	la := a.exp + signed(a.coeff.abs().to_string().length()) - 1
	lb := b.exp + signed(b.coeff.abs().to_string().length()) - 1

	if la != lb {
		if sa < 0 { return if la < lb { 1 } else { -1 } }
		return if la < lb { -1 } else { 1 }
	}

	if a.exp > b.exp { return (a.coeff * pow10(a.exp - b.exp)).compare(b.coeff) }

	return a.coeff.compare(b.coeff * pow10(b.exp - a.exp))
}

fn ov_fault(op &String, left, right Decimal) Decimal {
	lt := msstd_decimal_to_string(left)
	rt := msstd_decimal_to_string(right)
	msrt_post_fault(
		5,
		f"Decimal.{op}: overflow; found left {lt} and right {rt}; rounded magnitude must be at most 9.999999999999999999999999999999999e6144 (34 significant digits)",
	)
	return msstd_decimal_from_int(0)
}

fn round_dec_big(hold coeff &BigInt, exp Int) Decimal? {
	s := coeff.sign()
	if s == 0 { return msstd_decimal_from_int(0) }

	neg := s < 0
	var kept = coeff.abs()
	digs := signed(kept.to_string().length())
	q := exp + digs - DEC_DIGITS
	quantum := q.max(DEC_MIN_Q)
	drop := quantum - exp
	var cur_exp = exp

	if drop > 0 {
		if drop > digs { return msstd_decimal_from_int(0) }

		den := pow10(drop)
		rem := kept % den
		kept /= den

		cmp := (rem * big_int_of_int(2)).compare(den)
		odd := (kept % big_int_of_int(2)).sign() != 0
		if cmp > 0 or (cmp == 0 and odd) { kept += big_int_of_int(1) }
		cur_exp = quantum
	}

	return decimal_from_big(if neg { -kept } else { kept }, cur_exp)
}

// The exact sum of `ca` * 10^`ea` and `cb` * 10^`eb`, or, when the exponents are over
// 38 digits apart, a sum that keeps only the sign of the smaller term, which rounds the
// same.
fn aligned_sum(ca &BigInt, ea Int, cb &BigInt, eb Int) Scaled {
	if ea == eb { return Scaled(coeff: ca + cb, exp: ea) }

	top_a := ea + signed(ca.abs().to_string().length()) - 1
	top_b := eb + signed(cb.abs().to_string().length()) - 1

	if top_a - top_b > 38 {
		exp := top_a - 38
		return Scaled(coeff: ca * pow10(ea - exp) + big_int_of_int(cb.sign()), exp: exp)
	}

	if top_b - top_a > 38 {
		exp := top_b - 38
		return Scaled(coeff: big_int_of_int(ca.sign()) + cb * pow10(eb - exp), exp: exp)
	}

	if ea < eb { return Scaled(coeff: ca + cb * pow10(eb - ea), exp: ea) }

	return Scaled(coeff: ca * pow10(ea - eb) + cb, exp: eb)
}

fn combine(left, right Decimal, sub Bool) Decimal {
	a := decimal_split(left)
	b := decimal_split(right)
	if b.coeff.sign() == 0 { return left }
	if a.coeff.sign() == 0 {
		return if sub { msstd_decimal_negate(right) } else { right }
	}

	total := if sub {
		aligned_sum(a.coeff, a.exp, -b.coeff, b.exp)
	} else {
		aligned_sum(a.coeff, a.exp, b.coeff, b.exp)
	}
	return (
		round_dec_big(total.coeff, total.exp)
		or ov_fault(if sub { "-" } else { "+" }, left, right)
	)
}

fn msstd_decimal_add(left, right Decimal) Decimal {
	return combine(left, right, false)
}

fn msstd_decimal_subtract(left, right Decimal) Decimal {
	return combine(left, right, true)
}

fn msstd_decimal_multiply(left, right Decimal) Decimal {
	a := decimal_split(left)
	b := decimal_split(right)
	return round_dec_big(a.coeff * b.coeff, a.exp + b.exp) or ov_fault("*", left, right)
}

fn msstd_decimal_divide(left, right Decimal) Decimal {
	a := decimal_split(left)
	b := decimal_split(right)
	sa := a.coeff.sign()
	sb := b.coeff.sign()

	if sb == 0 {
		msrt_post_fault(
			4, "Decimal./: division by zero; right must be nonzero, found 0"
		)
		return msstd_decimal_from_int(0)
	}

	if sa == 0 { return msstd_decimal_from_int(0) }

	neg := (sa < 0) != (sb < 0)
	aa := a.coeff.abs()
	ab := b.coeff.abs()
	raw_sh := (
		DEC_DIGITS + 2 + signed(ab.to_string().length())
		- signed(aa.to_string().length())
	)
	sh := raw_sh.max(0)
	var exp = a.exp - b.exp - sh
	scaled := aa * pow10(sh)
	var q = scaled / ab
	rem := scaled % ab

	if rem.sign() != 0 {
		q = q * big_int_of_int(10) + big_int_of_int(1)
		exp -= 1
	}

	return round_dec_big(if neg { -q } else { q }, exp) or ov_fault("/", left, right)
}

fn pow10(n Int) BigInt {
	return big_int_of_int(10).pow(n).get_or(big_int_of_int(1))
}

fn rounds_up(mode RoundingMode, rem_cmp_half Int, odd, neg Bool) Bool {
	return match mode {
		RoundingMode.HalfEven => rem_cmp_half > 0 or (rem_cmp_half == 0 and odd)
		RoundingMode.HalfAwayFromZero => rem_cmp_half >= 0
		RoundingMode.TowardZero => false
		RoundingMode.Floor => neg
		RoundingMode.Ceil => not neg
	}
}

fn rounded_scaled(coeff &BigInt, drop Int, mode RoundingMode) BigInt {
	neg := coeff.sign() < 0

	if drop > 34 {
		away := (
			(mode == RoundingMode.Floor and neg)
			or (mode == RoundingMode.Ceil and not neg)
		)
		return big_int_of_int(if away { if neg { -1 } else { 1 } } else { 0 })
	}

	unit := pow10(drop)
	abs_c := coeff.abs()
	var q = abs_c / unit
	rem := abs_c % unit

	if rem.sign() != 0 {
		cmp := (rem * big_int_of_int(2)).compare(unit)
		odd := (q % big_int_of_int(2)).sign() != 0
		if rounds_up(mode, cmp, odd, neg) {
			q += big_int_of_int(1)
		}
	}

	return if neg { -q } else { q }
}

fn msstd_decimal_truncate_to_int(value Decimal) Int? {
	sp := decimal_split(value)
	if sp.coeff.sign() == 0 { return 0 }

	if sp.exp >= 0 {
		if sp.exp > 19 { return null }
		return (sp.coeff * pow10(sp.exp)).to_int()
	}

	if -sp.exp > 34 { return 0 }

	return (sp.coeff / pow10(-sp.exp)).to_int()
}

fn msstd_decimal_round(value Decimal, places Int, mode RoundingMode?) Decimal! {
	if places < -6144 or places > 6176 { return error(invalid_input()) }

	sp := decimal_split(value)
	if sp.coeff.sign() == 0 or sp.exp + places >= 0 { return ok(value) }

	q := rounded_scaled(sp.coeff, -(sp.exp + places), mode or RoundingMode.HalfEven)
	out := decimal_from_big(q, -places)
	if out == null { return error(out_of_range()) }

	return ok(out)
}

fn msstd_decimal_to_fixed(value Decimal, digits UInt, mode RoundingMode?) String! {
	if digits > 6176 { return error(invalid_input()) }

	sp := decimal_split(value)
	m := mode or RoundingMode.HalfEven
	var scaled = big_int_of_int(0)

	if sp.coeff.sign() != 0 {
		shift := sp.exp + signed(digits)
		scaled = if shift >= 0 {
			sp.coeff * pow10(shift)
		} else {
			rounded_scaled(sp.coeff, -shift, m)
		}
	}

	neg := scaled.sign() < 0
	raw := scaled.abs().to_string()
	var padded = digits + 1
	if raw.length() > digits { padded = raw.length() }

	full := "0".repeat(padded - raw.length()) + raw
	body := if digits == 0 {
		full
	} else {
		full.slice(0, padded - digits) + "." + full.slice(padded - digits, padded)
	}
	if neg { return ok("-" + body) }

	return ok(body)
}

// The decimal that `text` spells exactly; malformed or out-of-range text is `EBADMSG`.
fn decimal_parse(text &String) Decimal! {
	value := msstd_decimal_parse(text)
	if value != null { return ok(value) }

	return error(invalid_data())
}
