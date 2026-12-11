// ms: allow_effect ffi

import (
	BytesBuilder from "@std/bytes.ms",
	CInt, ConstPtr, Ptr, bytes_ptr, c_memory from "@std/c.ms",
	Decimal, RoundingMode from "@std/math/decimal.ms",
	BigInt, big_int_of_int, infinity from "@std/math/math.ms",

	signed from "@std/internal/runtime/count.ms",
	invalid_input, out_of_range from "@std/internal/runtime/errors.ms",
	Bignum,
	msrt_post_fault,
	msstd_big_bn,
	msstd_big_wrap,
	msstd_bn_must from "@std/internal/runtime/math.ms",
)

// Parses `text` into `value`; a nonzero status means the text is not exactly a Decimal.
export extern fn msstd_decimal_parse(text String, var value &Decimal) UInt8

export extern fn msstd_decimal_from_int(value Int) Decimal

extern fn msstd_decimal_parts(value Decimal, var lo &UInt64, var hi, exp &Int) Void

extern fn msstd_decimal_make(lo UInt64, hi, exp Int) Decimal

extern fn BN_lebin2bn(s ConstPtr[UInt8], len CInt, ret Ptr[Bignum]?) Ptr[Bignum]?

extern fn BN_bn2lebinpad(a ConstPtr[Bignum], to Ptr[UInt8], tolen CInt) CInt

extern fn BN_set_negative(b Ptr[Bignum], n CInt) Void

type Pair128 {
	lo UInt64
	hi Int
}

fn neg128(lo UInt64, hi Int) Pair128 {
	if lo == 0 { return Pair128(0, -hi) }
	return Pair128((~lo) + 1, ~hi)
}

export fn msstd_decimal_negate(value Decimal) Decimal {
	var lo UInt64 = 0
	var hi = 0
	var exp = 0
	msstd_decimal_parts(value, lo, hi, exp)
	if lo == 0 and hi == 0 { return msstd_decimal_make(0, 0, 0) }

	n128 := neg128(lo, hi)
	return msstd_decimal_make(n128.lo, n128.hi, exp)
}

fn msstd_decimal_split(value Decimal, var exp &Int) BigInt {
	var lo UInt64 = 0
	var hi = 0
	var e = 0
	msstd_decimal_parts(value, lo, hi, e)
	exp = e
	if lo == 0 and hi == 0 { return big_int_of_int(0) }

	neg := hi < 0
	mag := if neg { neg128(lo, hi) } else { Pair128(lo, hi) }
	var le = BytesBuilder()
	le.append_uint64_le(mag.lo)
	le.append_int64_le(mag.hi)

	raw := le.build()
	bn := BN_lebin2bn(bytes_ptr(raw), 16, null)
	msstd_bn_must(if bn != null { 1 } else { 0 })
	if neg and bn != null { BN_set_negative(bn, 1) }
	return msstd_big_wrap(bn)
}

// Stores the nonnegative `trimmed` coefficient, negated when `neg`, with exponent `exp`
// in `out`; 2 when memory for the conversion is unavailable.
fn store_coeff(hold trimmed &BigInt, neg Bool, exp Int, var out &Decimal) UInt8 {
	p := msstd_big_bn(trimmed)
	buf := c_memory[UInt8](16)

	if buf.is_error() {
		msstd_bn_must(0)
		return 2
	}

	mem := buf.get()
	var ok_n CInt = 0
	if p != null {
		ok_n = BN_bn2lebinpad(p, mem.pointer(), 16)
	}
	msstd_bn_must(if ok_n >= 0 { 1 } else { 0 })

	b := mem.to_bytes()
	z64 UInt64 := 0
	mlo := b.uint64_le(0).get_or(z64)
	mhi := b.int64_le(8).get_or(0)

	if neg {
		n128 := neg128(mlo, mhi)
		out = msstd_decimal_make(n128.lo, n128.hi, exp)
	} else {
		out = msstd_decimal_make(mlo, mhi, exp)
	}

	return 0
}

fn msstd_decimal_from_big(hold coeff &BigInt, exp Int, var out &Decimal) UInt8 {
	s := coeff.sign()

	if s == 0 {
		out = msstd_decimal_make(0, 0, 0)
		return 0
	}

	raw := coeff.abs().to_string()
	rb := raw.view_bytes()
	var n = rb.length()
	var tz = 0

	while n > 1 and rb[n - 1] == 48 {
		n -= 1
		tz += 1
	}

	cur_exp := exp + tz
	if signed(n) > DEC_DIGITS or cur_exp < DEC_MIN_Q or cur_exp + signed(n) - 1 > 6144 {
		return 2
	}

	trimmed := if tz > 0 { coeff.abs() / pow10(tz) } else { coeff.abs() }
	return store_coeff(trimmed, s < 0, cur_exp, out)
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

export fn msstd_decimal_to_string(value Decimal) String {
	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	s := coeff.sign()
	if s == 0 { return "0" }

	raw := coeff.abs().to_string()
	adj_exp := exp + signed(raw.length()) - 1
	raw_bytes := raw.to_bytes()
	var n = raw.length()
	while n > 1 and raw_bytes[n - 1] == 48 {
		n -= 1
	}

	dig := raw.slice(0, n)
	prefix := if s < 0 { "-" } else { "" }
	if adj_exp >= -6 and adj_exp <= 20 {
		return plain_notation(prefix, dig, n, adj_exp)
	}

	mant := if n > 1 {
		dig.slice(0, 1) + "." + dig.slice(1, n)
	} else {
		dig
	}
	es := if adj_exp >= 0 { "+" } else { "" }
	return f"{prefix}{mant}e{es}{adj_exp}"
}

// Zero with the sign of `s`, or an infinity when `infinite`.
fn saturated(s Int, infinite Bool) Float {
	if infinite { return if s < 0 { -infinity } else { infinity } }
	return if s < 0 { -0.0 } else { 0.0 }
}

export fn msstd_decimal_to_float(value Decimal) Float {
	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	s := coeff.sign()
	if s == 0 { return 0.0 }

	raw := coeff.abs().to_string()
	adj := exp + signed(raw.length()) - 1
	if adj > 309 { return saturated(s, true) }
	if adj < -325 { return saturated(s, false) }

	prefix := if s < 0 { "-" } else { "" }
	f := f"{prefix}{raw}e{exp}".parse_float()
	if f != null { return f }

	return saturated(s, adj >= 0)
}

export fn msstd_decimal_compare(left, right Decimal) Int {
	var ea = 0
	var eb = 0
	ca := msstd_decimal_split(left, ea)
	cb := msstd_decimal_split(right, eb)
	sa := ca.sign()
	sb := cb.sign()
	if ea == eb or sa != sb or sa == 0 or sb == 0 {
		return ca.compare(cb)
	}

	la := ea + signed(ca.abs().to_string().length()) - 1
	lb := eb + signed(cb.abs().to_string().length()) - 1

	if la != lb {
		if sa < 0 { return if la < lb { 1 } else { -1 } }
		return if la < lb { -1 } else { 1 }
	}

	if ea > eb { return (ca * pow10(ea - eb)).compare(cb) }

	return ca.compare(cb * pow10(eb - ea))
}

fn ov_fault(op &String, left, right Decimal) Void {
	lt := msstd_decimal_to_string(left)
	rt := msstd_decimal_to_string(right)
	msrt_post_fault(
		5,
		f"Decimal.{op}: overflow; found left {lt} and right {rt}; rounded magnitude must be at most 9.999999999999999999999999999999999e6144 (34 significant digits)",
	)
}

fn round_dec_big(hold coeff &BigInt, exp Int, var out &Decimal) Bool {
	s := coeff.sign()

	if s == 0 {
		out = msstd_decimal_from_int(0)
		return true
	}

	neg := s < 0
	var kept = coeff.abs()
	digs := signed(kept.to_string().length())
	q := exp + digs - DEC_DIGITS
	quantum := if q > DEC_MIN_Q { q } else { DEC_MIN_Q }
	drop := quantum - exp
	var cur_exp = exp

	if drop > 0 {
		if drop > digs {
			out = msstd_decimal_from_int(0)
			return true
		}

		den := pow10(drop)
		rem := kept % den
		kept /= den

		cmp := (rem * big_int_of_int(2)).compare(den)
		odd := (kept % big_int_of_int(2)).sign() != 0
		if cmp > 0 or (cmp == 0 and odd) {
			kept += big_int_of_int(1)
		}
		cur_exp = quantum
	}

	signed_kept := if neg { -kept } else { kept }
	return msstd_decimal_from_big(signed_kept, cur_exp, out) == 0
}

// A coefficient and its exponent.
type Scaled {
	coeff BigInt
	exp Int
}

// The exact sum of `ca` * 10^`ea` and `cb` * 10^`eb`, or, when the exponents are over
// 38 digits apart, a sum that keeps only the sign of the smaller term, which rounds the
// same.
fn aligned_sum(hold ca &BigInt, ea Int, hold cb &BigInt, eb Int) Scaled {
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
	var ea = 0
	var eb = 0
	ca := msstd_decimal_split(left, ea)
	cb := msstd_decimal_split(right, eb)
	if cb.sign() == 0 { return left }
	if ca.sign() == 0 { return if sub { msstd_decimal_negate(right) } else { right } }

	cb_eff := if sub { -cb } else { cb }
	total := aligned_sum(ca, ea, cb_eff, eb)
	var out = msstd_decimal_from_int(0)
	if not round_dec_big(total.coeff, total.exp, out) {
		ov_fault(if sub { "-" } else { "+" }, left, right)
	}
	return out
}

export fn msstd_decimal_add(left, right Decimal) Decimal {
	return combine(left, right, false)
}

export fn msstd_decimal_subtract(left, right Decimal) Decimal {
	return combine(left, right, true)
}

export fn msstd_decimal_multiply(left, right Decimal) Decimal {
	var ea = 0
	var eb = 0
	ca := msstd_decimal_split(left, ea)
	cb := msstd_decimal_split(right, eb)
	var out = msstd_decimal_from_int(0)
	if not round_dec_big(ca * cb, ea + eb, out) {
		ov_fault("*", left, right)
	}
	return out
}

export fn msstd_decimal_divide(left, right Decimal) Decimal {
	var ea = 0
	var eb = 0
	ca := msstd_decimal_split(left, ea)
	cb := msstd_decimal_split(right, eb)
	sa := ca.sign()
	sb := cb.sign()

	if sb == 0 {
		msrt_post_fault(
			4, "Decimal./: division by zero; right must be nonzero, found 0"
		)
		return msstd_decimal_from_int(0)
	}

	if sa == 0 { return msstd_decimal_from_int(0) }

	neg := (sa < 0) != (sb < 0)
	aa := ca.abs()
	ab := cb.abs()
	raw_sh := (
		DEC_DIGITS + 2 + signed(ab.to_string().length())
		- signed(aa.to_string().length())
	)
	sh := if raw_sh > 0 { raw_sh } else { 0 }
	var exp = ea - eb - sh
	scaled := aa * pow10(sh)
	var q = scaled / ab
	rem := scaled % ab

	if rem.sign() != 0 {
		q = q * big_int_of_int(10) + big_int_of_int(1)
		exp -= 1
	}

	var out = msstd_decimal_from_int(0)
	if not round_dec_big(if neg { -q } else { q }, exp, out) {
		ov_fault("/", left, right)
	}
	return out
}

fn pow10(n Int) BigInt {
	return big_int_of_int(10).pow(n).get_or(big_int_of_int(1))
}

fn rounds_up(mode RoundingMode, rem_cmp_half Int, odd, neg Bool) Bool {
	match mode {
		RoundingMode.HalfEven => return rem_cmp_half > 0 or (rem_cmp_half == 0 and odd)
		RoundingMode.HalfAwayFromZero => return rem_cmp_half >= 0
		RoundingMode.TowardZero => return false
		RoundingMode.Floor => return neg
		RoundingMode.Ceil => return not neg
	}
}

fn rounded_scaled(hold coeff &BigInt, drop Int, mode RoundingMode) BigInt {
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

export fn msstd_decimal_truncate_to_int(value Decimal) Int? {
	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	if coeff.sign() == 0 { return 0 }

	if exp >= 0 {
		if exp > 19 { return null }
		return (coeff * pow10(exp)).to_int()
	}

	if -exp > 34 { return 0 }

	return (coeff / pow10(-exp)).to_int()
}

export fn msstd_decimal_round(value Decimal, places Int, mode RoundingMode?) Decimal! {
	if places < -6144 or places > 6176 {
		return error(invalid_input())
	}

	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	if coeff.sign() == 0 or exp + places >= 0 { return ok(value) }

	m := mode or RoundingMode.HalfEven
	q := rounded_scaled(coeff, -(exp + places), m)
	var out = msstd_decimal_from_int(0)
	if msstd_decimal_from_big(q, -places, out) != 0 {
		return error(out_of_range())
	}

	return ok(out)
}

export fn msstd_decimal_to_fixed(
	value Decimal, digits UInt, mode RoundingMode?
) String! {
	if digits > 6176 {
		return error(invalid_input())
	}

	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	m := mode or RoundingMode.HalfEven
	var scaled = big_int_of_int(0)

	if coeff.sign() != 0 {
		shift := exp + signed(digits)

		if shift >= 0 {
			scaled = coeff * pow10(shift)
		} else {
			scaled = rounded_scaled(coeff, -shift, m)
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
