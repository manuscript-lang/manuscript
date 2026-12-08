import (
	Decimal, RoundingMode from "@std/math/decimal.ms",
	BigInt, big_int_of_int, infinity, parse_float from "@std/math/math.ms",

	msrt_post_fault from "@std/internal/math.ms",
)

// Parses `text` into `value`; a nonzero status means the text is not exactly a Decimal.
export extern fn msstd_decimal_parse(text String, var value Decimal) UInt8

export extern fn msstd_decimal_negate(value Decimal) Decimal

export extern fn msstd_decimal_from_int(value Int) Decimal

extern fn msstd_decimal_split(value Decimal, var exp Int) BigInt

extern fn msstd_decimal_from_big(hold coeff BigInt, exp Int, var out Decimal) UInt8

DEC_DIGITS := 34
DEC_MIN_Q := -6176

export fn msstd_decimal_to_string(value Decimal) String {
	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	s := coeff.sign()
	if s == 0 { return "0" }

	raw := coeff.abs().to_string()
	adj_exp := exp + raw.length() - 1
	raw_bytes := raw.to_bytes()
	var n = raw.length()
	while n > 1 and raw_bytes[n - 1] == 48 {
		n -= 1
	}

	dig := raw.slice(0, n)
	prefix := if s < 0 { "-" } else { "" }

	if adj_exp >= -6 and adj_exp <= 20 {
		pt := adj_exp + 1
		if pt <= 0 {
			return prefix + "0." + "0".repeat(-pt) + dig
		}
		if pt >= n {
			return prefix + dig + "0".repeat(pt - n)
		}

		return prefix + dig.slice(0, pt) + "." + dig.slice(pt, n)
	}

	mant := if n > 1 {
		dig.slice(0, 1) + "." + dig.slice(1, n)
	} else {
		dig
	}
	es := if adj_exp >= 0 { "+" } else { "" }
	return f"{prefix}{mant}e{es}{adj_exp}"
}

export fn msstd_decimal_to_float(value Decimal) Float {
	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	s := coeff.sign()
	if s == 0 { return 0.0 }

	raw := coeff.abs().to_string()
	adj := exp + raw.length() - 1
	if adj > 309 { return if s < 0 { -infinity } else { infinity } }
	if adj < -325 { return if s < 0 { -0.0 } else { 0.0 } }

	prefix := if s < 0 { "-" } else { "" }
	if f := parse_float(f"{prefix}{raw}e{exp}") { return f }
	if adj < 0 { return if s < 0 { -0.0 } else { 0.0 } }

	return if s < 0 { -infinity } else { infinity }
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

	la := ea + ca.abs().to_string().length() - 1
	lb := eb + cb.abs().to_string().length() - 1

	if la != lb {
		if sa < 0 { return if la < lb { 1 } else { -1 } }
		return if la < lb { -1 } else { 1 }
	}

	if ea > eb { return (ca * pow10(ea - eb)).compare(cb) }

	return ca.compare(cb * pow10(eb - ea))
}

fn ov_fault(op String, left, right Decimal) Void {
	lt := msstd_decimal_to_string(left)
	rt := msstd_decimal_to_string(right)
	msrt_post_fault(
		5,
		f"Decimal.{op}: overflow; found left {lt} and right {rt}; rounded magnitude must be at most 9.999999999999999999999999999999999e6144 (34 significant digits)",
	)
}

fn round_dec_big(hold coeff BigInt, exp Int, var out Decimal) Bool {
	s := coeff.sign()

	if s == 0 {
		out = msstd_decimal_from_int(0)
		return true
	}

	neg := s < 0
	var kept = coeff.abs()
	digs := kept.to_string().length()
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

fn combine(left, right Decimal, sub Bool) Decimal {
	var ea = 0
	var eb = 0
	ca := msstd_decimal_split(left, ea)
	cb := msstd_decimal_split(right, eb)
	if cb.sign() == 0 { return left }
	if ca.sign() == 0 { return if sub { msstd_decimal_negate(right) } else { right } }

	cb_eff := if sub { -cb } else { cb }
	var sum = big_int_of_int(0)
	var exp = ea

	if ea == eb {
		sum = ca + cb_eff
	} else {
		top_a := ea + ca.abs().to_string().length() - 1
		top_b := eb + cb_eff.abs().to_string().length() - 1

		if top_a - top_b > 38 {
			exp = top_a - 38
			sum = ca * pow10(ea - exp) + big_int_of_int(cb_eff.sign())
		} else if top_b - top_a > 38 {
			exp = top_b - 38
			sum = big_int_of_int(ca.sign()) + cb_eff * pow10(eb - exp)
		} else if ea < eb {
			exp = ea
			sum = ca + cb_eff * pow10(eb - ea)
		} else {
			exp = eb
			sum = ca * pow10(ea - eb) + cb_eff
		}
	}

	var out = msstd_decimal_from_int(0)
	if not round_dec_big(sum, exp, out) {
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
			4,
			"Decimal./: division by zero; right must be nonzero, found 0",
		)
		return msstd_decimal_from_int(0)
	}

	if sa == 0 { return msstd_decimal_from_int(0) }

	neg := (sa < 0) != (sb < 0)
	aa := ca.abs()
	ab := cb.abs()
	raw_sh := DEC_DIGITS + 2 + ab.to_string().length() - aa.to_string().length()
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

fn rounded_scaled(hold coeff BigInt, drop Int, mode RoundingMode) BigInt {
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
		return error(Error("invalid input", kind: "EINVAL"))
	}

	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	if coeff.sign() == 0 or exp + places >= 0 { return ok(value) }

	m := mode or RoundingMode.HalfEven
	q := rounded_scaled(coeff, -(exp + places), m)
	var out = msstd_decimal_from_int(0)
	if msstd_decimal_from_big(q, -places, out) != 0 {
		return error(Error("value out of range", kind: "ERANGE"))
	}

	return ok(out)
}

export fn msstd_decimal_to_fixed(
	value Decimal,
	digits Int,
	mode RoundingMode?,
) String! {
	if digits < 0 or digits > 6176 {
		return error(Error("invalid input", kind: "EINVAL"))
	}

	var exp = 0
	coeff := msstd_decimal_split(value, exp)
	m := mode or RoundingMode.HalfEven
	var scaled = big_int_of_int(0)

	if coeff.sign() != 0 {
		shift := exp + digits

		if shift >= 0 {
			scaled = coeff * pow10(shift)
		} else {
			scaled = rounded_scaled(coeff, -shift, m)
		}
	}

	neg := scaled.sign() < 0
	raw := scaled.abs().to_string()
	padded := if raw.length() > digits { raw.length() } else { digits + 1 }
	full := "0".repeat(padded - raw.length()) + raw
	body := if digits == 0 {
		full
	} else {
		full.slice(0, padded - digits) + "." + full.slice(padded - digits, padded)
	}
	if neg { return ok("-" + body) }

	return ok(body)
}
